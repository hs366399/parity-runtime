#include "CliInput.h"
#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace Parity::Cli::Detail
{
    namespace
    {
        using Json = nlohmann::json;
        using Parity::Detail::ActionCodecBudget;

        class ArgumentReader final : public nlohmann::json_sax<Json>
        {
        public:
            explicit ArgumentReader(ActionCodecBudget& budget) : budget_(budget)
            {
            }

            bool null() override
            {
                return Add(ActionValue{});
            }

            bool boolean(bool value) override
            {
                return Add(ActionValue{value});
            }

            bool number_integer(number_integer_t value) override
            {
                return Add(ActionValue{value});
            }

            bool number_unsigned(number_unsigned_t value) override
            {
                return Add(ActionValue{value});
            }

            bool number_float(number_float_t, const string_t& token) override
            {
                // The vendor reports out-of-range integer lexemes through this callback too.
                const auto number = ReadNumber<double>(token);
                if (token.find_first_of(".eE") == std::string_view::npos || !number)
                {
                    return Fail("cli_json_number");
                }
                return Add(ActionValue{*number});
            }

            bool string(string_t& text) override
            {
                if (!budget_.TakeText(text))
                {
                    return Fail("cli_codec_budget");
                }
                return Add(ActionValue{std::move(text)});
            }

            bool binary(binary_t&) override
            {
                return Fail("cli_json");
            }

            bool start_object(std::size_t) override
            {
                return Open(ActionValue{ActionValue::Record{}});
            }

            bool start_array(std::size_t) override
            {
                if (depth_ == 0)
                {
                    return Fail("cli_json_object");
                }
                return Open(ActionValue{ActionValue::List{}});
            }

            bool key(string_t& text) override
            {
                auto& frame = frames_[depth_ - 1];
                const auto& record = std::get<ActionValue::Record>(frame.container.data);
                if (std::ranges::find(record, text, &ActionValueField::name) != record.end())
                {
                    return Fail("cli_duplicate_argument");
                }
                if (record.size() == ActionCodecLimits::MaxEntries || !budget_.TakeText(text))
                {
                    return Fail("cli_codec_budget");
                }
                frame.key = std::move(text);
                return true;
            }

            bool end_object() override
            {
                return Close();
            }

            bool end_array() override
            {
                return Close();
            }

            bool parse_error(std::size_t, const std::string&,
                             const nlohmann::detail::exception&) override
            {
                return false;
            }

            [[nodiscard]] std::string_view Reason() const noexcept
            {
                return reason_;
            }

            [[nodiscard]] ActionValue::Record Take() &&
            {
                return std::move(arguments_);
            }

        private:
            struct Frame
            {
                ActionValue container;
                std::string key;
            };

            bool Fail(std::string_view reason) noexcept
            {
                reason_ = reason;
                return false;
            }

            bool Open(ActionValue container)
            {
                if (depth_ != 0 && !budget_.Enter(depth_))
                {
                    return Fail("cli_codec_budget");
                }
                frames_[depth_++] = Frame{std::move(container), {}};
                return true;
            }

            bool Close()
            {
                auto container = std::move(frames_[--depth_].container);
                if (depth_ == 0)
                {
                    arguments_ = std::get<ActionValue::Record>(std::move(container.data));
                    return true;
                }
                return Store(std::move(container));
            }

            bool Add(ActionValue value)
            {
                if (depth_ == 0)
                {
                    return Fail("cli_json_object");
                }
                if (!budget_.Enter(depth_))
                {
                    return Fail("cli_codec_budget");
                }
                return Store(std::move(value));
            }

            bool Store(ActionValue value)
            {
                auto& frame = frames_[depth_ - 1];
                if (auto* list = std::get_if<ActionValue::List>(&frame.container.data))
                {
                    if (list->size() == ActionCodecLimits::MaxEntries)
                    {
                        return Fail("cli_codec_budget");
                    }
                    list->push_back(std::move(value));
                }
                else
                {
                    std::get<ActionValue::Record>(frame.container.data)
                        .push_back({std::move(frame.key), std::move(value)});
                }
                return true;
            }

            ActionCodecBudget& budget_;
            std::array<Frame, ActionCodecLimits::MaxDepth + 1> frames_{};
            ActionValue::Record arguments_;
            std::size_t depth_ = 0;
            std::string_view reason_ = "cli_json";
        };
    } // namespace

    Result<ActionValue::Record> ParseJsonArguments(std::string_view token, std::size_t index,
                                                   ActionCodecBudget& budget)
    {
        ArgumentReader reader(budget);
        if (token.starts_with("\xef\xbb\xbf") ||
            !Json::sax_parse(token.begin(), token.end(), &reader))
        {
            return Result<ActionValue::Record>::Failure(
                InputError(reader.Reason(), "Invalid JSON argument record", index));
        }
        return Result<ActionValue::Record>::Success(std::move(reader).Take());
    }
} // namespace Parity::Cli::Detail

#include "Rpc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Parity::Mcp::Wire
{
    namespace
    {
        // Reject limits and duplicates before insertion into the DOM.
        class Reader final : public nlohmann::json_sax<Json>
        {
        public:
            bool null() override
            {
                return Add(nullptr);
            }
            bool boolean(bool value) override
            {
                return Add(value);
            }
            bool number_integer(number_integer_t value) override
            {
                return Add(value);
            }
            bool number_unsigned(number_unsigned_t value) override
            {
                return Add(value);
            }
            bool number_float(number_float_t value, const string_t& token) override
            {
                return std::isfinite(value) && token.find_first_of(".eE") != string_t::npos &&
                       Add(value);
            }
            bool string(string_t& value) override
            {
                return Add(std::move(value));
            }
            bool binary(binary_t&) override
            {
                return false;
            }
            bool start_object(std::size_t) override
            {
                return Open(Json::object());
            }
            bool start_array(std::size_t) override
            {
                return Open(Json::array());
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
            bool key(string_t& text) override
            {
                auto& frame = frames_[depth_ - 1];
                if (frame.body.size() == ActionCodecLimits::MaxEntries || frame.body.contains(text))
                {
                    return false;
                }
                frame.key = std::move(text);
                return true;
            }

            Json root;

        private:
            struct Frame
            {
                Json body;
                std::string key;
            };
            bool Add(Json value)
            {
                return ++nodes_ <= ActionCodecLimits::MaxNodes &&
                       depth_ < ActionCodecLimits::MaxDepth && Store(std::move(value));
            }
            bool Store(Json value)
            {
                if (depth_ == 0)
                {
                    root = std::move(value);
                    return true;
                }
                auto& frame = frames_[depth_ - 1];
                if (frame.body.size() == ActionCodecLimits::MaxEntries)
                {
                    return false;
                }
                if (frame.body.is_array())
                {
                    frame.body.push_back(std::move(value));
                }
                else
                {
                    frame.body[std::move(frame.key)] = std::move(value);
                }
                return true;
            }
            bool Open(Json container)
            {
                if (depth_ == ActionCodecLimits::MaxDepth || ++nodes_ > ActionCodecLimits::MaxNodes)
                {
                    return false;
                }
                frames_[depth_++].body = std::move(container);
                return true;
            }
            bool Close()
            {
                return Store(std::move(frames_[--depth_].body));
            }

            std::array<Frame, ActionCodecLimits::MaxDepth> frames_;
            std::size_t depth_ = 0;
            std::size_t nodes_ = 0;
        };
    } // namespace

    bool ValidId(const Json& id)
    {
        return id.is_number_integer() ||
               (id.is_string() && id.get_ref<const std::string&>().size() <= 128);
    }

    std::variant<Request, Reply> Parse(std::string_view body)
    {
        if (body.size() > LoopbackHttp::MaxBodyBytes)
        {
            return Reply{413, {}};
        }
        Reader reader;
        if (body.find(char{0}) != std::string_view::npos ||
            !Json::sax_parse(body.begin(), body.end(), &reader))
        {
            return Error(nullptr, -32700, "Parse error");
        }
        auto& object = reader.root;
        if (object.is_object() && !object.contains("method") &&
            (object.contains("result") || object.contains("error")))
        {
            // The JSON-only server has no outstanding server-to-client requests.
            return Reply{400, {}};
        }
        if (!object.is_object() || !object.contains("jsonrpc") || object["jsonrpc"] != "2.0" ||
            !object.contains("method") || !object["method"].is_string() ||
            (object.contains("id") && !ValidId(object["id"])) || object.contains("result") ||
            object.contains("error"))
        {
            return Error(nullptr, -32600, "Invalid request");
        }
        auto id = object.contains("id") ? std::move(object["id"]) : Json(nullptr);
        auto method = std::move(object["method"]).get<std::string>();
        auto params = object.contains("params") ? std::move(object["params"]) : Json::object();
        return Request{std::move(id), std::move(method), std::move(params)};
    }

    Reply Success(const Json& id, Json result)
    {
        Json payload = {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
        return {200, payload.dump()};
    }

    Reply Error(const Json& id, int code, std::string_view message)
    {
        Json payload = {
            {"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
        return {200, payload.dump()};
    }

    namespace
    {
        Json WriteValue(const ActionValue& value)
        {
            return std::visit(
                [&](const auto& entry) -> Json
                {
                    using T = std::decay_t<decltype(entry)>;
                    if constexpr (std::is_same_v<T, ActionValue::Null>)
                    {
                        return nullptr;
                    }
                    else if constexpr (std::is_same_v<T, ActionValue::List>)
                    {
                        auto list = Json::array();
                        for (const auto& item : entry)
                        {
                            list.push_back(WriteValue(item));
                        }
                        return list;
                    }
                    else if constexpr (std::is_same_v<T, ActionValue::Record>)
                    {
                        auto record = Json::object();
                        for (const auto& field : entry)
                        {
                            record[field.name] = WriteValue(field.value);
                        }
                        return record;
                    }
                    else
                    {
                        return entry;
                    }
                },
                value.data);
        }

        std::string_view ErrorName(ErrorCode code)
        {
            switch (code)
            {
            case ErrorCode::InvalidArguments:
                return "invalid_arguments";
            case ErrorCode::NotFound:
                return "not_found";
            case ErrorCode::Unavailable:
                return "unavailable";
            case ErrorCode::PermissionDenied:
                return "permission_denied";
            case ErrorCode::Conflict:
                return "conflict";
            case ErrorCode::Cancelled:
                return "cancelled";
            case ErrorCode::Timeout:
                return "timeout";
            case ErrorCode::IoError:
                return "io_error";
            default:
                return "internal_error";
            }
        }

        Json TextItem(const Json& content)
        {
            return Json::array({{{"type", "text"}, {"text", content.dump()}}});
        }

        template <typename T> Json IntegerSchema()
        {
            using Limits = std::numeric_limits<T>;
            return {{"type", "integer"}, {"minimum", Limits::min()}, {"maximum", Limits::max()}};
        }

        Json ObjectSchema(Json properties, Json required)
        {
            return {{"type", "object"},
                    {"properties", std::move(properties)},
                    {"required", std::move(required)},
                    {"additionalProperties", false}};
        }

        Json Schema(ActionValueKind kind, const ActionTypeSchema* details = nullptr)
        {
            switch (kind)
            {
            case ActionValueKind::Bool:
                return {{"type", "boolean"}};
            case ActionValueKind::Int8:
                return IntegerSchema<std::int8_t>();
            case ActionValueKind::UInt8:
                return IntegerSchema<std::uint8_t>();
            case ActionValueKind::Int16:
                return IntegerSchema<std::int16_t>();
            case ActionValueKind::UInt16:
                return IntegerSchema<std::uint16_t>();
            case ActionValueKind::Int32:
                return IntegerSchema<std::int32_t>();
            case ActionValueKind::UInt32:
                return IntegerSchema<std::uint32_t>();
            case ActionValueKind::Int64:
                return IntegerSchema<std::int64_t>();
            case ActionValueKind::UInt64:
                return IntegerSchema<std::uint64_t>();
            case ActionValueKind::Float32:
            case ActionValueKind::Float64:
                return {{"type", "number"}};
            case ActionValueKind::Utf8String:
            case ActionValueKind::Path:
                return {{"type", "string"}};
            case ActionValueKind::Enum:
                return {{"type", "string"}, {"enum", details->names}};
            case ActionValueKind::List:
                return {{"type", "array"},
                        {"maxItems", ActionCodecLimits::MaxEntries},
                        {"items", Schema(details->children[0].kind, &details->children[0])}};
            case ActionValueKind::Optional:
                return {
                    {"anyOf", Json::array({Schema(details->children[0].kind, &details->children[0]),
                                           {{"type", "null"}}})}};
            case ActionValueKind::Record:
            {
                auto fields = Json::object();
                for (std::size_t i = 0; i < details->children.size(); ++i)
                {
                    const auto& child = details->children[i];
                    fields[details->names[i]] = Schema(child.kind, &child);
                }
                return ObjectSchema(std::move(fields), details->names);
            }
            default:
                return {{"type", "null"}};
            }
        }
    } // namespace

    Reply ToolError(const Json& id, const Parity::Error& error)
    {
        Json content = {{"code", ErrorName(error.Code())}};
        if (const auto reason = error.Reason())
        {
            constexpr std::string_view allowed[] = {"queue_full",
                                                    "dispatcher_closed",
                                                    "payload_too_large",
                                                    "dedup_capacity",
                                                    "invocation_in_progress",
                                                    "outcome_unavailable",
                                                    "busy",
                                                    "nested_call",
                                                    "argument_out_of_range",
                                                    "file_extension_not_allowed",
                                                    "empty_path",
                                                    "missing_field",
                                                    "incompatible_value_type",
                                                    "numeric_out_of_range",
                                                    "unknown_field",
                                                    "invalid_enum_symbol",
                                                    "record_shape",
                                                    "stale_revision",
                                                    "revision_unavailable",
                                                    "action_denied",
                                                    "approval_required"};
            if (std::ranges::find(allowed, *reason) != std::end(allowed))
            {
                content["reason"] = *reason;
            }
        }
        return Success(id, {{"content", TextItem(content)}, {"isError", true}});
    }

    Reply ToolResult(const Json& id, const ActionInvocationResult& result)
    {
        Json content = {{"value", WriteValue(result.value)}, {"changed", result.changed}};
        if (result.revision)
        {
            content["revision"] = *result.revision;
        }
        return Success(id, {{"content", TextItem(content)}, {"structuredContent", content}});
    }

    ActionValue ReadValue(const Json& json)
    {
        if (json.is_object())
        {
            ActionValue::Record record;
            record.reserve(json.size());
            for (const auto& [name, value] : json.items())
            {
                record.push_back({name, ReadValue(value)});
            }
            return {std::move(record)};
        }
        if (json.is_array())
        {
            ActionValue::List list;
            list.reserve(json.size());
            for (const auto& value : json)
            {
                list.push_back(ReadValue(value));
            }
            return {std::move(list)};
        }
        if (json.is_number_unsigned())
        {
            return {json.get<std::uint64_t>()};
        }
        if (json.is_number_integer())
        {
            return {json.get<std::int64_t>()};
        }
        if (json.is_number_float())
        {
            return {json.get<double>()};
        }
        if (json.is_boolean())
        {
            return {json.get<bool>()};
        }
        if (json.is_string())
        {
            return {json.get<std::string>()};
        }
        return {};
    }

    Json Describe(const ActionDescriptor& action)
    {
        auto properties = Json::object();
        auto required = Json::array();
        for (const auto& argument : action.arguments)
        {
            auto schema =
                Schema(argument.kind, argument.typeDetails ? &*argument.typeDetails : nullptr);
            if (argument.range)
            {
                const auto number = [](const auto value)
                {
                    return Json(value);
                };
                schema["minimum"] = std::visit(number, argument.range->minimum);
                schema["maximum"] = std::visit(number, argument.range->maximum);
            }
            properties[argument.name] = std::move(schema);
            required.push_back(argument.name);
        }
        auto output = ObjectSchema(
            {{"value",
              Schema(action.result, action.resultDetails ? &*action.resultDetails : nullptr)},
             {"revision", IntegerSchema<std::uint64_t>()},
             {"changed", {{"type", "boolean"}}}},
            Json::array({"value", "changed"}));
        Json tool = {{"name", action.id.Text()},
                     {"description", action.description},
                     {"inputSchema", ObjectSchema(std::move(properties), std::move(required))},
                     {"outputSchema", std::move(output)}};
        if (action.risk == ActionRisk::Read)
        {
            tool["annotations"] = {{"readOnlyHint", true}};
        }
        else if (action.risk == ActionRisk::MutateDestructive)
        {
            tool["annotations"] = {{"destructiveHint", true}};
        }
        return tool;
    }
} // namespace Parity::Mcp::Wire

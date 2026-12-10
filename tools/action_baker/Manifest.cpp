#include "Manifest.h"

#include <Parity/Actions/ActionRef.h>
#include <Parity/Core/Detail/Utf8.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <fstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Parity::Tools::ActionBaker
{
    namespace
    {
        using Kind = ActionValueKind;
        using TypeCatalog = std::unordered_map<std::string_view, const ActionTypeSchema*>;

        constexpr std::string_view Name(Kind kind)
        {
            constexpr std::array<std::string_view, 19> names{
                "",      "void",   "bool",     "int8",   "uint8",   "int16",   "uint16",
                "int32", "uint32", "int64",    "uint64", "float32", "float64", "utf8_string",
                "path",  "enum",   "optional", "list",   "record"};
            const auto index = static_cast<std::size_t>(kind);
            return index < names.size() ? names[index] : std::string_view{};
        }

        constexpr std::string_view Name(ActionRisk risk)
        {
            constexpr std::array<std::string_view, 5> names{
                "", "read", "mutate_reversible", "mutate_destructive", "external_effect"};
            return names[static_cast<std::size_t>(risk)];
        }

        constexpr std::string_view Name(ActionSemanticKind kind)
        {
            constexpr std::array<std::string_view, 7> names{
                "", "file_open", "set_number", "set_bool", "set_enum", "select", "query"};
            return names[static_cast<std::size_t>(kind)];
        }

        bool Complex(Kind kind)
        {
            return kind == Kind::Enum || kind == Kind::Record || kind == Kind::Optional ||
                   kind == Kind::List;
        }

        bool ValidType(const ActionTypeSchema& schema, Detail::ActionCodecBudget& budget,
                       TypeCatalog& namedTypes, std::size_t depth)
        {
            if (Name(schema.kind).empty() || schema.kind == Kind::Void || !budget.Enter(depth) ||
                !budget.CanEnterChildren(schema.children.size(), depth))
            {
                return false;
            }
            if (schema.kind == Kind::Optional || schema.kind == Kind::List)
            {
                return schema.typeId.empty() && schema.names.empty() &&
                       schema.children.size() == 1 &&
                       (schema.kind != Kind::Optional ||
                        schema.children[0].kind != Kind::Optional) &&
                       ValidType(schema.children[0], budget, namedTypes, depth + 1);
            }
            if (schema.kind != Kind::Enum && schema.kind != Kind::Record)
            {
                return schema.typeId.empty() && schema.names.empty() && schema.children.empty();
            }

            const bool validMembers = schema.kind == Kind::Enum
                                          ? !schema.names.empty() && schema.children.empty()
                                          : schema.names.size() == schema.children.size();
            if (!validMembers || schema.names.size() > ActionCodecLimits::MaxEntries ||
                !Detail::IsQualifiedActionId(schema.typeId, 64, false) ||
                !budget.TakeText(schema.typeId))
            {
                return false;
            }
            std::unordered_set<std::string_view> names;
            for (const auto& name : schema.names)
            {
                if (name.empty() || name.find('\0') != std::string::npos ||
                    !budget.TakeText(name) || !names.insert(name).second)
                {
                    return false;
                }
            }
            for (const auto& child : schema.children)
            {
                if (!ValidType(child, budget, namedTypes, depth + 1))
                {
                    return false;
                }
            }
            const auto [prior, inserted] = namedTypes.try_emplace(schema.typeId, &schema);
            return inserted || *prior->second == schema;
        }

        bool ValidType(Kind kind, const std::optional<ActionTypeSchema>& details,
                       TypeCatalog& namedTypes, bool allowVoid)
        {
            if (Name(kind).empty() || (kind == Kind::Void && !allowVoid) ||
                Complex(kind) != details.has_value())
            {
                return false;
            }
            Detail::ActionCodecBudget budget;
            return !details ||
                   (details->kind == kind && ValidType(*details, budget, namedTypes, 1));
        }

        void String(std::string& json, std::string_view value)
        {
            constexpr std::string_view hex = "0123456789abcdef";
            json.push_back('"');
            for (const char character : value)
            {
                const auto byte = static_cast<unsigned char>(character);
                if (character == '"' || character == '\\')
                {
                    json.push_back('\\');
                    json.push_back(character);
                }
                else if (byte < 0x20)
                {
                    json.append("\\u00");
                    json.push_back(hex[byte >> 4]);
                    json.push_back(hex[byte & 0xf]);
                }
                else
                {
                    json.push_back(character);
                }
            }
            json.push_back('"');
        }

        template <typename N> void Number(std::string& json, N value)
        {
            std::array<char, 64> chars;
            const auto [end, error] =
                std::to_chars(chars.data(), chars.data() + chars.size(), value);
            if (error != std::errc{})
            {
                throw std::system_error(std::make_error_code(error));
            }
            json.append(chars.data(), end);
        }

        void Strings(std::string& json, const std::vector<std::string>& strings)
        {
            json.push_back('[');
            for (std::size_t i = 0; i < strings.size(); ++i)
            {
                if (i != 0)
                {
                    json.push_back(',');
                }
                String(json, strings[i]);
            }
            json.push_back(']');
        }

        void Type(std::string& json, Kind kind, const ActionTypeSchema* schema)
        {
            json.append("{\"kind\":");
            String(json, Name(kind));
            if (kind == Kind::Optional || kind == Kind::List)
            {
                json.append(kind == Kind::Optional ? ",\"value\":" : ",\"items\":");
                Type(json, schema->children[0].kind, &schema->children[0]);
            }
            else if (kind == Kind::Record || kind == Kind::Enum)
            {
                json.append(",\"id\":");
                String(json, schema->typeId);
                if (kind == Kind::Enum)
                {
                    json.append(",\"symbols\":");
                    Strings(json, schema->names);
                }
                else
                {
                    json.append(",\"fields\":[");
                    for (std::size_t i = 0; i < schema->names.size(); ++i)
                    {
                        if (i != 0)
                        {
                            json.push_back(',');
                        }
                        json.append("{\"name\":");
                        String(json, schema->names[i]);
                        json.append(",\"type\":");
                        Type(json, schema->children[i].kind, &schema->children[i]);
                        json.push_back('}');
                    }
                    json.push_back(']');
                }
            }
            json.push_back('}');
        }

        void SerializeAction(std::string& json, const ActionDescriptor& action)
        {
            json.append("{\"id\":");
            String(json, action.id.Text());
            json.append(",\"schema_revision\":");
            Number(json, action.schemaRevision);
            json.append(",\"description\":");
            String(json, action.description);
            json.append(",\"risk\":");
            String(json, Name(action.risk));
            json.append(",\"arguments\":[");
            for (std::size_t i = 0; i < action.arguments.size(); ++i)
            {
                const auto& argument = action.arguments[i];
                if (i != 0)
                {
                    json.push_back(',');
                }
                json.append("{\"name\":");
                String(json, argument.name);
                json.append(",\"type\":");
                Type(json, argument.kind, argument.typeDetails ? &*argument.typeDetails : nullptr);
                if (argument.range)
                {
                    const auto append = [&](auto value)
                    {
                        Number(json, value);
                    };
                    json.append(",\"range\":{\"minimum\":");
                    std::visit(append, argument.range->minimum);
                    json.append(",\"maximum\":");
                    std::visit(append, argument.range->maximum);
                    json.push_back('}');
                }
                json.push_back('}');
            }
            json.append("],\"result\":");
            Type(json, action.result, action.resultDetails ? &*action.resultDetails : nullptr);
            if (action.semantics.kind != ActionSemanticKind::None)
            {
                json.append(",\"semantic\":{\"kind\":");
                String(json, Name(action.semantics.kind));
                if (action.semantics.kind == ActionSemanticKind::FileOpen)
                {
                    json.append(",\"file_extensions\":");
                    Strings(json, action.semantics.fileExtensions);
                }
                json.push_back('}');
            }
            json.push_back('}');
        }

        class StagedFile
        {
        public:
            explicit StagedFile(const std::filesystem::path& parent)
            {
                const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
                const std::string prefix = ".parity-bake-" + std::to_string(ticks) + "-";
                for (unsigned attempt = 0; attempt < 32; ++attempt)
                {
                    auto directory = parent / (prefix + std::to_string(attempt));
                    auto file = directory / "manifest.json";
                    if (std::filesystem::create_directory(directory))
                    {
                        directory_.swap(directory);
                        file_.swap(file);
                        break;
                    }
                }
            }

            ~StagedFile()
            {
                if (!file_.empty())
                {
                    std::error_code ignored;
                    std::filesystem::remove(file_, ignored);
                    std::filesystem::remove(directory_, ignored);
                }
            }

            StagedFile(const StagedFile&) = delete;
            StagedFile& operator=(const StagedFile&) = delete;

            [[nodiscard]] const std::filesystem::path& Path() const noexcept
            {
                return file_;
            }

        private:
            std::filesystem::path directory_;
            std::filesystem::path file_;
        };
    } // namespace

    Result<std::string> BuildManifest(std::span<const ActionDescriptor> actions)
    {
        using Out = Result<std::string>;
        return Detail::GuardResult(
            [&]() -> Out
            {
                std::vector<const ActionDescriptor*> sorted;
                sorted.reserve(actions.size());
                for (const auto& action : actions)
                {
                    sorted.push_back(&action);
                }
                const auto id = [](const ActionDescriptor* action)
                {
                    return action->id.Text();
                };
                std::ranges::sort(sorted, {}, id);
                if (std::ranges::adjacent_find(sorted, {}, id) != sorted.end())
                {
                    return Out::Failure({ErrorCode::Conflict,
                                         "Duplicate manifest action ID",
                                         {},
                                         "duplicate_action_id"});
                }

                TypeCatalog namedTypes;
                for (const auto* action : sorted)
                {
                    if (!Detail::ActionRecord::HasValidDescriptor(*action) ||
                        !Detail::IsValidUtf8(action->description) ||
                        !ValidType(action->result, action->resultDetails, namedTypes, true) ||
                        !std::ranges::all_of(action->arguments,
                                             [&](const ActionArgumentSchema& arg)
                                             {
                                                 return ValidType(arg.kind, arg.typeDetails,
                                                                  namedTypes, false);
                                             }))
                    {
                        return Out::Failure({ErrorCode::InvalidArguments,
                                             "Invalid action manifest schema",
                                             {},
                                             "invalid_manifest_schema"});
                    }
                }
                std::string json = "{\"actions\":[";
                for (std::size_t i = 0; i < sorted.size(); ++i)
                {
                    json.append(i == 0 ? "\n  " : ",\n  ");
                    SerializeAction(json, *sorted[i]);
                }
                if (!sorted.empty())
                {
                    json.push_back('\n');
                }
                json.append("]}\n");
                return Out::Success(std::move(json));
            });
    }

    Result<void> PublishManifest(const std::filesystem::path& output, std::string_view manifest)
    {
        using Out = Result<void>;
        try
        {
            if (!output.has_filename() || !std::in_range<std::streamsize>(manifest.size()))
            {
                return Out::Failure(Error::Builtin(ErrorCode::InvalidArguments));
            }
            const StagedFile staged(output.parent_path());
            std::ofstream stream(staged.Path(), std::ios::binary);
            stream.write(manifest.data(), static_cast<std::streamsize>(manifest.size()));
            stream.close();
            if (!stream)
            {
                return Out::Failure({ErrorCode::IoError, "Could not write action manifest"});
            }
            std::filesystem::rename(staged.Path(), output);
            return Out::Success();
        }
        catch (const std::filesystem::filesystem_error&)
        {
            return Out::Failure({ErrorCode::IoError, "Could not publish action manifest"});
        }
        catch (const std::bad_alloc&)
        {
            return Out::Failure(Error::Builtin(ErrorCode::Unavailable));
        }
    }
} // namespace Parity::Tools::ActionBaker

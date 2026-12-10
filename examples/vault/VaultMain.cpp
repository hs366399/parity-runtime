#include <Parity/Application/ManagedApplication.h>
#include <Parity/Cli/Entry.h>

#include "VaultSurface.h"
#if defined(PARITY_VAULT_MCP)
#include <Parity/Mcp/ManagedServer.h>
#endif

#include <Windows.h>
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>

namespace Parity::Vault
{
    namespace
    {
        constexpr std::size_t MaxConfigBytes = 32 * 1024;
        using Json = nlohmann::json;

        template <typename T> Result<T> Reject(std::string_view reason)
        {
            return Result<T>::Failure({ErrorCode::InvalidArguments, {}, {}, reason});
        }

        Result<VaultPolicy> LoadPolicy(const std::filesystem::path& file)
        {
            std::ifstream input(file, std::ios::binary);
            if (!input)
            {
                return Reject<VaultPolicy>("vault_config_unavailable");
            }
            std::string text(MaxConfigBytes + 1, '\0');
            input.read(text.data(), static_cast<std::streamsize>(text.size()));
            text.resize(static_cast<std::size_t>(input.gcount()));
            if (input.bad() || text.empty() || text.size() > MaxConfigBytes)
            {
                return Reject<VaultPolicy>("vault_invalid_config");
            }
            const auto bounded = [](int depth, Json::parse_event_t, Json&)
            {
                return depth <= 6;
            };
            const auto json = Json::parse(text, bounded, false);
            if (!json.is_object())
            {
                return Reject<VaultPolicy>("vault_invalid_config");
            }
            try
            {
                VaultPolicy policy;
                policy.repository = json.at("repository").get<std::string>();
                policy.localRestore = json.value("localRestore", false);
                policy.operatorObserveAgent = json.value("operatorObserveAgent", false);
                if (const auto agent = json.find("agent"); agent != json.end())
                {
                    if (!agent->is_object())
                    {
                        return Reject<VaultPolicy>("vault_invalid_config");
                    }
                    policy.mcp = agent->value("enabled", false);
                    policy.agentWrite = agent->value("write", false);
                    policy.agentBackup = agent->value("backup", false);
                    policy.agentRestore = agent->value("restore", false);
                    const auto port = agent->value("port", std::int64_t{0});
                    if (port < 0 || port > 65535)
                    {
                        return Reject<VaultPolicy>("vault_invalid_config");
                    }
                    policy.port = static_cast<std::uint16_t>(port);
                }
                constexpr std::array groups{
                    std::pair{"sources", ResourcePurpose::Read},
                    std::pair{"destinations", ResourcePurpose::RestoreWrite}};
                for (const auto& [key, purpose] : groups)
                {
                    const auto descriptors = json.value(key, Json::array());
                    if (!descriptors.is_array() || descriptors.size() > 32)
                    {
                        return Reject<VaultPolicy>("vault_invalid_config");
                    }
                    for (const auto& entry : descriptors)
                    {
                        const auto id = entry.at("id").get<std::string>();
                        ResourceId resource{};
                        const auto parsed =
                            std::from_chars(id.data(), id.data() + id.size(), resource.value);
                        if (parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size() ||
                            id != std::to_string(resource.value) || resource.value < 2 ||
                            std::ranges::any_of(
                                policy.roots,
                                [&](const RootPolicy& root)
                                {
                                    return root.id == resource;
                                }))
                        {
                            return Reject<VaultPolicy>("vault_invalid_config");
                        }
                        auto excludes = entry.value("exclusions", std::vector<FilePath>{});
                        if (excludes.size() > 32 ||
                            (purpose != ResourcePurpose::Read && !excludes.empty()))
                        {
                            return Reject<VaultPolicy>("vault_invalid_config");
                        }
                        policy.roots.push_back({resource, entry.at("path").get<std::string>(),
                                                purpose, entry.value("agent", false),
                                                std::move(excludes)});
                    }
                }
                return Result<VaultPolicy>::Success(std::move(policy));
            }
            catch (const Json::exception&)
            {
                return Reject<VaultPolicy>("vault_invalid_config");
            }
        }

        class VaultApp final : public ManagedApplicationModule
        {
        public:
            VaultApp()
                : ManagedApplicationModule(
                      {ActionPolicy{[this](std::string_view, const ActionId& id,
                                           const InvocationContext& context)
                                    {
                                        return surface_ ? surface_->Approve(id, context)
                                                        : Reject<void>("vault_config_required");
                                    }},
                       std::nullopt})
            {
            }

            Result<bool> Continue(Cli::OneShotCompletion& completion)
            {
                const auto receipt = DecodeActionValue<Wire::Admission>(*completion.value);
                if (!receipt || !jobs_)
                {
                    return Result<bool>::Success(false);
                }
                oneShot_ = &completion;
                pending_ = receipt->job;
                return Result<bool>::Success(true);
            }

        private:
            Result<void> ComposeManaged(ManagedAppContext& context) override
            {
                const auto args = context.App().GetArguments();
                const bool initialize = args.size() == 1 && args.front() == "--initialize";
                const bool mcp = args.size() == 1 && args.front() == "--mcp";
                if (!args.empty() && !initialize && !mcp)
                {
                    return Reject<void>("vault_invalid_launch");
                }
                std::array<wchar_t, 32768> configPath{};
                const auto size = GetEnvironmentVariableW(L"PARITY_VAULT_CONFIG", configPath.data(),
                                                          static_cast<DWORD>(configPath.size()));
                auto& authority = *context.Actions()->Registry().Authority();
                if (size == 0 && args.empty())
                {
                    surface_ = std::make_unique<VaultSurface>(authority, VaultPolicy{});
                    return context.BindActions(*surface_, Bindings);
                }
                if (size == 0 || size >= configPath.size())
                {
                    return Reject<void>("vault_config_required");
                }
                auto config =
                    LoadPolicy(std::filesystem::path(std::wstring_view(configPath.data(), size)));
                if (!config)
                {
                    return Result<void>::Failure(config.GetError());
                }
                surface_ = std::make_unique<VaultSurface>(authority, std::move(config).TakeValue());
                auto root = surface_->ServiceRepository();
                if (!root)
                {
                    return Result<void>::Failure(root.GetError());
                }
                auto repo = initialize ? Repository::Initialize(std::move(root).TakeValue())
                                       : Repository::Open(std::move(root).TakeValue());
                if (!repo)
                {
                    return Result<void>::Failure(repo.GetError());
                }
                if (initialize)
                {
                    std::cout << "Vault repository initialized\n";
                    return Result<void>::Success();
                }
                auto service = std::make_unique<JobService>(
                    std::move(repo).TakeValue(), JobService::SourceResolver{},
                    JobService::WallClock{},
                    [this](const DailySchedule& schedule, ResourceId id)
                    {
                        return surface_->ResolveSchedule(schedule, id);
                    });
                jobs_ = service.get();
                surface_->Attach(*jobs_);
                auto added = context.App().AddService(std::move(service));
                if (!added)
                {
                    return added;
                }
                auto bound = context.BindActions(*surface_, Bindings);
                if (!bound || !mcp)
                {
                    return bound;
                }
#if defined(PARITY_VAULT_MCP)
                const auto& policy = surface_->Policy();
                if (!policy.mcp)
                {
                    return Reject<void>("vault_mcp_disabled");
                }
                auto principal = authority.Issue(
                    AgentActor, {.read = true,
                                 .mutateReversible = policy.agentWrite,
                                 .externalEffect = policy.agentBackup || policy.agentRestore});
                if (!principal)
                {
                    return Result<void>::Failure(principal.GetError());
                }
                surface_->SetAgent(principal.Value());
                std::array<char, 65> token{};
                const auto count = GetEnvironmentVariableA("PARITY_VAULT_MCP_BEARER", token.data(),
                                                           static_cast<DWORD>(token.size()));
                const auto configured = Mcp::EnableManagedServer(
                    context, {std::move(principal).TakeValue(),
                              count < token.size() ? std::string_view(token.data(), count)
                                                   : std::string_view{},
                              policy.port, [](std::uint16_t port)
                              {
                                  std::cout << "VAULT_MCP_PORT=" << port << std::endl;
                                  return Result<void>::Success();
                              }});
                SecureZeroMemory(token.data(), token.size());
                return configured;
#else
                return Reject<void>("vault_mcp_unavailable");
#endif
            }

            Result<ApplicationWork> TickManaged(ManagedAppContext&) override
            {
                using Out = Result<ApplicationWork>;
                if (!jobs_)
                {
                    return Out::Success(ApplicationWork::Stop);
                }
#if defined(PARITY_VAULT_HOLD_FIXTURE)
                // The fixture holds publication while managed dispatch stays live. The driver may
                // release a successful job after observing it, or the admitting caller can cancel.
                const auto records = jobs_->Catalog().Jobs();
                if (!records.empty() && records.back().status == JobStatus::Running &&
                    GetFileAttributesW(L"release-vault-fixture") == INVALID_FILE_ATTRIBUTES)
                {
                    const auto live = jobs_->Status(records.back().id);
                    if (live && live->status == JobStatus::Running)
                    {
                        return Out::Success(ApplicationWork::Idle);
                    }
                }
#endif
                const auto published = jobs_->PublishReady();
                if (!published)
                {
                    return Out::Failure(published.GetError());
                }
                if (oneShot_)
                {
                    const auto snapshot = surface_->Terminal(pending_);
                    if (!snapshot)
                    {
                        return Out::Failure(snapshot.GetError());
                    }
                    if (snapshot->terminal)
                    {
                        auto encoded = EncodeActionValue(snapshot.Value());
                        if (!encoded)
                        {
                            return Out::Failure(encoded.GetError());
                        }
                        *oneShot_->value = std::move(encoded).TakeValue();
                        oneShot_->failed = snapshot->terminal->status != "succeeded";
                        oneShot_->complete = true;
                        oneShot_ = nullptr;
                        return Out::Success(ApplicationWork::Stop);
                    }
                }
                return Out::Success(ApplicationWork::Idle);
            }

            std::unique_ptr<VaultSurface> surface_;
            JobService* jobs_ = nullptr;
            Cli::OneShotCompletion* oneShot_ = nullptr;
            std::string pending_;
        };

        Result<bool> Continue(ApplicationModule& module, Cli::OneShotCompletion& slot)
        {
            auto* vault = dynamic_cast<VaultApp*>(&module);
            return vault ? vault->Continue(slot) : Reject<bool>("vault_invalid_launch");
        }
    } // namespace
} // namespace Parity::Vault

namespace Parity
{
    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity Vault"}, std::make_unique<Vault::VaultApp>()});
    }
} // namespace Parity

namespace Parity::Cli
{
    EntryOptions ConfigureEntry() noexcept
    {
        return {"parity_vault",
                Vault::LocalActor,
                {.read = true, .mutateReversible = true, .externalEffect = true},
                Vault::Continue};
    }
} // namespace Parity::Cli

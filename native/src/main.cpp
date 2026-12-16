#include "PCH.h"

#include "Mcm.h"
#include "Party.h"
#include "Growth.h"
#include "Proto.h"
#include "Skills.h"
#include "RealCast.h"
#include "Wheel.h"

#include <spdlog/sinks/basic_file_sink.h>

namespace
{

    void InitLog()
    {
        auto path = SKSE::log::log_directory();
        if (!path) {
            return;
        }
        *path /= "FollowerAutoInstinct.log";
        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
        auto logger = std::make_shared<spdlog::logger>("fai", std::move(sink));
        logger->set_level(spdlog::level::info);
        logger->flush_on(spdlog::level::info);
        logger->set_pattern("[%H:%M:%S.%e] %v");
        spdlog::set_default_logger(std::move(logger));
    }

    // (1.2) the SKSE co-save: the uses toward each follower's next skill point
    void OnSave(SKSE::SerializationInterface* a_intfc) { fai::skills::Save(a_intfc); }

    void OnLoad(SKSE::SerializationInterface* a_intfc)
    {
        std::uint32_t type = 0, version = 0, length = 0;
        while (a_intfc->GetNextRecordInfo(type, version, length)) {
            if (type == 'SKPR') {
                fai::skills::Load(a_intfc, version, length);
            }
        }
    }

    void OnRevert(SKSE::SerializationInterface*) { fai::skills::Revert(); }

    void OnSKSEMessage(SKSE::MessagingInterface::Message* a_msg)
    {
        switch (a_msg->type) {
        case SKSE::MessagingInterface::kDataLoaded:
            fai::proto::OnDataLoaded();
            break;
        case SKSE::MessagingInterface::kPreLoadGame:
            fai::party::RestoreStyles("load");
            fai::proto::OnPreLoad();
            break;
        case SKSE::MessagingInterface::kSaveGame:
            fai::realcast::EndAll("save");  // no lent spell in the save (every save, also back to back)
            if (fai::party::BeginSave()) {
                fai::party::SaveStyles();  // the original for the write, the class style back right after
                fai::growth::BeforeSave();  // no growth ability in the save
                fai::party::EndSave();
            }
            break;
        case SKSE::MessagingInterface::kPostLoadGame:
        case SKSE::MessagingInterface::kNewGame:
            fai::proto::OnGameLoaded();
            break;
        default:
            break;
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
    InitLog();
    SKSE::InitInfo info{};
    info.log = false;  // own logger above; the default would truncate and replace it
    SKSE::Init(a_skse, info);

    spdlog::info("FAI {} game {}", fai::mcm::kVersion, a_skse->RuntimeVersion().string());

    // one trampoline for every call hook: input dispatch, D3D init, present
    SKSE::AllocTrampoline(64);
    fai::wheel::InstallRender();

    if (auto* papyrus = SKSE::GetPapyrusInterface()) {
        papyrus->Register(fai::mcm::RegisterNatives);
    }
    if (auto* ser = SKSE::GetSerializationInterface()) {
        ser->SetUniqueID('FAIN');
        ser->SetSaveCallback(OnSave);
        ser->SetLoadCallback(OnLoad);
        ser->SetRevertCallback(OnRevert);
    }
    if (auto* messaging = SKSE::GetMessagingInterface()) {
        messaging->RegisterListener(OnSKSEMessage);
    }
    return true;
}

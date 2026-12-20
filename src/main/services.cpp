// SPDX-License-Identifier: GPL-2.0-or-later
#include "orbis/internals/libs.h"
#include "orbis/internals/kernel/kernel.h"
#include "orbis/internals/sysmodule/sysmodule.h"
#include "orbis/internals/system/userservice.h"
#include "orbis/internals/system/systemservice.h"
#include "orbis/internals/system/commondialog.h"
#include "orbis/internals/system/msgdialog.h"
#include "orbis/internals/pad/pad.h"
#include "orbis/internals/audio/audioout.h"
#include "orbis/internals/ajm/ajm.h"
#include "orbis/internals/playgo/playgo.h"
#include "orbis/internals/save_data/savedata.h"
#include "orbis/internals/save_data/dialog/savedatadialog.h"
#include "orbis/internals/app_content/app_content.h"
#include "orbis/internals/disc_map/disc_map.h"
#include "orbis/internals/gnmdriver/gnmdriver.h"
#include "orbis/internals/rtc/rtc.h"
#include "orbis/internals/videoout/video_out.h"
#include "orbis/internals/error_dialog/error_dialog.h"
#include "orbis/internals/invitation_dialog/invitation_dialog.h"
#include "orbis/internals/game_custom_data_dialog/game_custom_data_dialog.h"
#include "orbis/internals/game_live_streaming/gamelivestreaming.h"
#include "orbis/internals/companion/companion_httpd.h"
#include "orbis/internals/screenshot/screenshot.h"
#include "orbis/internals/voice/voice.h"
#include "orbis/internals/avplayer/avplayer.h"
#include "orbis/internals/pngdec/pngdec.h"
#include "orbis/internals/net/net.h"
#include "orbis/internals/network/netctl.h"
#include "orbis/internals/network/http.h"
#include "orbis/internals/network/ssl.h"
#include "orbis/internals/np/np_manager.h"
#include "orbis/internals/np/np_common.h"
#include "orbis/internals/np/np_matching2.h"
#include "orbis/internals/np/np_score.h"
#include "orbis/internals/np/np_tus.h"
#include "orbis/internals/np/np_utility.h"
#include "orbis/internals/np/np_web_api.h"
#include "orbis/internals/np/np_commerce.h"

void LinkSymbolImpl(Core::Loader::SymbolsResolver* sym, const char* nid, const char* lib,
                    u16 version, const char* mod, u64 address, Core::Loader::SymbolType type) {
    sym->AddSymbol({nid, {}, lib, version, mod, type}, address);
}
namespace Libraries {
namespace Videodec { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace NpTrophy { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Xml { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
void InitHLELibs(Core::Loader::SymbolsResolver* sym) {
    Kernel::RegisterLib(sym);
    SysModule::RegisterLib(sym);
    UserService::RegisterLib(sym);
    SystemService::RegisterLib(sym);
    CommonDialog::RegisterLib(sym);
    MsgDialog::RegisterLib(sym);
    Pad::RegisterLib(sym);
    AudioOut::RegisterLib(sym);
    Ajm::RegisterLib(sym);
    Videodec::RegisterLib(sym);
    PlayGo::RegisterLib(sym);
    NpTrophy::RegisterLib(sym);
    SaveData::RegisterLib(sym);
    SaveData::Dialog::RegisterLib(sym);
    AppContent::RegisterLib(sym);
    GnmDriver::RegisterLib(sym);
    VideoOut::RegisterLib(sym);
    ErrorDialog::RegisterLib(sym);
    InvitationDialog::RegisterLib(sym);
    GameCustomDataDialog::RegisterLib(sym);
    GameLiveStreaming::RegisterLib(sym);
    CompanionHttpd::RegisterLib(sym);
    ScreenShot::RegisterLib(sym);
    Voice::RegisterLib(sym);
    Rtc::RegisterLib(sym);
    DiscMap::RegisterLib(sym);
    AvPlayer::RegisterLib(sym);
    PngDec::RegisterLib(sym);
    Xml::RegisterLib(sym);
    Net::RegisterLib(sym);
    NetCtl::RegisterLib(sym);
    Http::RegisterLib(sym);
    Ssl::RegisterLib(sym);
    Np::NpManager::RegisterLib(sym);
    Np::NpCommon::RegisterLib(sym);
    Np::NpMatching2::RegisterLib(sym);
    Np::NpScore::RegisterLib(sym);
    Np::NpTus::RegisterLib(sym);
    Np::NpUtility::RegisterLib(sym);
    Np::NpWebApi::RegisterLib(sym);
    Np::NpCommerce::RegisterLib(sym);
}
}

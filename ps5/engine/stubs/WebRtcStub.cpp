// PS5: no WebRTC (libdatachannel needs OpenSSL and an online web master). Direct UDP/TCP play stays.
#define NOMINMAX
#pragma pack(push, 8)
#include <cstring>
#include <string>
#include <nlohmann/json.hpp>
#pragma pack(pop)
#include "UnIpDrv.h"
#include "UnTcpNetDriver.h"
#include "WebRtc.h"

UBOOL UTcpNetDriver::WebRtcConnect( FURL& ConnectURL, FString& Error ) { Error = TEXT("WebRTC is not available on this platform"); return 0; }
void UTcpNetDriver::WebRtcListen() {}
void UTcpNetDriver::WebRtcTick() {}
void UTcpNetDriver::WebRtcDestroy() {}
UBOOL WebRtcHostState( const char* ) { return 0; }
FString WebRtcListedDetails( const FString& ) { return FString(); }
extern "C" IPDRV_API void WebRtcHostThroughWebMaster() {}
UBOOL WebRtcPeerSend( FWebRtcPeer*, const void*, INT ) { return 0; }
void WebRtcRemovePeer( FWebRtcHost*, FWebRtcPeer* ) {}
INT WebRtcQueryOpen( const FString&, const FString& ) { return 0; }
UBOOL WebRtcQuerySend( INT, const BYTE*, INT ) { return 0; }
INT WebRtcQueryRecv( INT, BYTE*, INT ) { return 0; }
void WebRtcQueryClose( INT ) {}
std::string WebRtcJsonString( const nlohmann::json& Object, const char* Key, size_t Max )
{
	auto It = Object.find( Key );
	return It!=Object.end() && It->is_string() && It->get_ref<const std::string&>().size()<=Max ? It->get<std::string>() : std::string();
}

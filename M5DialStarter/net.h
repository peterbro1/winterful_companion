// Everything that talks to the internet: Wi-Fi, the clock (NTP), weather (Open-Meteo), the friend
// pager (your relay server) and over-the-air updates (a manifest URL, normally the GitHub release).
// It all runs in one background task on core 0, so a slow network never stalls the screen or the
// knob on core 1; the UI only swaps small structs with it under a lock.
#pragma once
#include <Arduino.h>

// Settings the companion app sends (MSG_SETTINGS); kept in flash so they work with the PC off.
struct NetConfig {
  char  ssid[33]      = "";
  char  pass[65]      = "";
  bool  weatherOn     = false;
  float lat = 0, lon  = 0;
  bool  fahrenheit    = false;
  bool  pagerOn       = false;
  char  group[24]     = "";
  char  name[24]      = "";
  char  pagerUrl[96]  = "";
  char  otaUrl[160]   = "";
};

enum WifiState : uint8_t { WIFI_ST_OFF, WIFI_ST_CONNECTING, WIFI_ST_CONNECTED, WIFI_ST_FAILED };

// A snapshot of what the network side knows, for the screen and the Status message.
struct NetStatus {
  WifiState wifi        = WIFI_ST_OFF;
  char      ip[16]      = "";
  bool      haveWeather = false;
  int       tempNow     = 0;          // in the configured unit
  int       weatherCode = 0;          // WMO code
  bool      haveOffset  = false;      // utcOffsetSec is from the weather service (follows DST)
  int       utcOffsetSec = 0;
  bool      pagerUp     = false;      // last pager poll succeeded
  char      otaVersion[16] = "";      // newer firmware found online ("" = none)
  int       otaProgress = -1;         // 0-100 while installing over Wi-Fi, -1 otherwise
};

// kind: "play" (wanna play?), "ok" (I'm in) or "no" (not now); age in s.
struct Page { int id; char from[24]; char kind[8]; int age; };

// Who's around in the group, from the relay with every poll: everyone online, plus everyone the
// latest "wanna play?" (of the last 15 minutes) involved, and what they did with it.
enum RosterState : uint8_t { RS_NONE, RS_HOST, RS_IN, RS_OUT, RS_GOT };
struct RosterPerson { char name[16]; RosterState state; bool online; bool me; };
constexpr int ROSTER_MAX = 16;
struct Roster {
  uint32_t rev = 0;           // bumped on every change, so the UI can tell
  bool     known = false;     // a roster has arrived (the relay is new enough)
  int      page = 0;          // the page's id, 0 = no recent page
  int      age = 0;           // its age in s, when the roster arrived
  uint32_t at = 0;            // millis() then
  int      count = 0;
  RosterPerson people[ROSTER_MAX];
};

void netBegin(const char* fwVersion, const char* deviceId);
void netSetConfig(const NetConfig& c);
void netGetStatus(NetStatus& out);
bool netPopPage(Page& out);           // incoming pages from friends, oldest first
void netSendPage(const char* kind);   // queued; sent on the next pager round (a few seconds).
                                      // "ok" / "no" answer the last "play" page received
void netGetRoster(Roster& out);
void netAllowOta(bool allow);         // the UI says when installing an update won't interrupt anyone
const char* weatherText(int code);    // short words for a WMO weather code

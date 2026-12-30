/* Public Remote Play application configuration for the LAN account-ID fallback.
 * Hotaru 9968d428, src/chiaki/session_real.c (same definitions as 9f80f93).
 * No user credentials. Review separately if the upstream OAuth client changes.
 * Core owns the primary device login and saved sessions. */
#pragma once
#define PSN_CLIENT_ID "ba495a24-818c-472b-b12d-ff231c1b5745"
#define PSN_REDIRECT  "https://remoteplay.dl.playstation.net/remoteplay/redirect"
#define PSN_SCOPE                                                                                                      \
    "psn:clientapp%20referenceDataService:countryConfig.read%20"                                                       \
    "pushNotification:webSocket.desktop.connect%20sessionManager:remotePlaySession.system.update"
#define PSN_AUTH_URL                                                                                                   \
    "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/authorize"                                                \
    "?service_entity=urn:service-entity:psn&response_type=code&client_id=" PSN_CLIENT_ID "&redirect_uri=" PSN_REDIRECT \
    "&scope=" PSN_SCOPE "&request_locale=en_US&ui=pr"                                                                  \
    "&service_logo=ps&layout_type=popup&smcid=remoteplay&prompt=always&PlatformPrivacyWs1=minimal&"
#define PSN_TOKEN_URL     "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token"
#define PSN_CLIENT_SECRET "mvaiZkRsAsI1IBkY" /* chiaki-ng gui/include/psnaccountid.h */
#define PSN_SCOPE_PLAIN                                                                                                \
    "psn:clientapp referenceDataService:countryConfig.read "                                                           \
    "pushNotification:webSocket.desktop.connect sessionManager:remotePlaySession.system.update"

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PR_VERSION_STRING "2.0.0"

typedef enum PrDeviceIcon {
    PR_ICON_AUTO = 0,
    PR_ICON_MOUSE = 1,
    PR_ICON_KEYBOARD = 2,
    PR_ICON_HEADSET = 3,
    PR_ICON_EARBUDS = 4,
    PR_ICON_CONTROLLER = 5,
    PR_ICON_STYLUS = 6,
    PR_ICON_SPEAKER = 7,
    PR_ICON_GENERIC = 8
} PrDeviceIcon;

typedef enum PrTransport {
    PR_TRANSPORT_UNKNOWN = 0,
    PR_TRANSPORT_BLUETOOTH = 1,
    PR_TRANSPORT_USB_24G = 2,
    PR_TRANSPORT_USB_WIRED = 3,
    PR_TRANSPORT_NEARLINK = 4,
    PR_TRANSPORT_CONTROLLER = 5
} PrTransport;

typedef enum PrTrayStyle {
    PR_TRAY_SEGMENTED = 0,
    PR_TRAY_CONCENTRIC = 1,
    PR_TRAY_DOT_RING = 2
} PrTrayStyle;

typedef enum PrThemeMode {
    PR_THEME_SYSTEM = 0,
    PR_THEME_LIGHT = 1,
    PR_THEME_DARK = 2
} PrThemeMode;

typedef enum PrUpdateState {
    PR_UPDATE_IDLE = 0,
    PR_UPDATE_CHECKING = 1,
    PR_UPDATE_UP_TO_DATE = 2,
    PR_UPDATE_AVAILABLE = 3,
    PR_UPDATE_DOWNLOADING = 4,
    PR_UPDATE_VERIFYING = 5,
    PR_UPDATE_INSTALLING = 6,
    PR_UPDATE_ERROR = 7
} PrUpdateState;

typedef struct PrDevice {
    char id[160];                  /* Canonical device ID (after multi-mode linking) */
    char name[128];                /* Hardware or catalog display name */
    char alias[64];                /* Empty string if no custom alias */
    char source[64];               /* Protocol or provider label */
    char level_description[64];    /* Optional coarse text (e.g., "High"); empty for exact % */
    char note[128];                /* Optional extra status note */
    PrTransport transport;
    PrDeviceIcon auto_icon;
    PrDeviceIcon custom_icon;      /* PR_ICON_AUTO => fall back to auto_icon */
    int32_t battery;               /* -1 if unavailable, otherwise 0..100 */
    int32_t gauge;                 /* -1 if unavailable, otherwise 0..100 (coarse/voltage) */
    int32_t vendor_display;        /* -1 if unavailable, vendor-binned 0..100 */
    int32_t secondary_battery;     /* -1 if N/A (e.g., TWS right earbud) */
    int32_t case_battery;          /* -1 if N/A (e.g., AirPods / TWS charging case) */
    bool connected;
    bool receiver_present;
    bool charging;
    bool is_cached;
    bool is_estimated;
    bool hidden_from_tray;
    bool pinned_to_taskbar;        /* Independent taskbar numeric/badge tray icon */
    bool supports_alias;           /* False for transient xinput slots */
    int32_t custom_low_threshold;  /* 0 => inherit global, 10..50 => per-device override */
    int64_t updated_unix_ms;
} PrDevice;

typedef struct PrJournalDevice {
    char id[160];
    char name[128];
    char alias[64];
    PrTransport transport;
    PrDeviceIcon icon;
    int32_t last_battery;          /* -1 if unknown */
    int64_t last_seen_unix_ms;
    int32_t sample_count;
} PrJournalDevice;

typedef struct PrLinkCandidate {
    char id[160];
    char label[160];
    PrTransport transport;
    bool is_linked;
    bool is_suggested;             /* Heuristic auto-link suggestion */
} PrLinkCandidate;

typedef struct PrSample {
    int64_t timestamp_unix_ms;
    int32_t battery;               /* -1 if unavailable */
    int32_t vendor_display;        /* -1 if unavailable */
    bool charging;
    bool gap_before;               /* Continuity break before this sample */
} PrSample;

typedef struct PrEnduranceStats {
    bool valid;
    int64_t last_charged_unix_ms;  /* 0 if never observed charging */
    double drain_pct_per_hour;
    double estimated_hours_left;
} PrEnduranceStats;

typedef struct PrProviderInfo {
    char name[64];
    char coverage[256];
    char verification[256];
    int32_t device_count;
    char warning[160];
} PrProviderInfo;

typedef struct PrCatalogStats {
    int32_t brand_count;
    int32_t device_entry_count;
    int32_t oem_platform_count;
    int32_t custom_entry_count;
} PrCatalogStats;

typedef struct PrUpdateInfo {
    PrUpdateState state;
    char current_version[32];
    char latest_version[32];
    char release_url[256];
    char message[256];
    int32_t progress_percent;      /* 0..100 */
    bool has_update;
} PrUpdateInfo;

typedef struct PrPreferences {
    PrTrayStyle tray_style;
    bool concentric_color_rings;
    bool prefer_vendor_display;
    PrThemeMode theme;
    char language[16];             /* "auto", "zh-CN", "en-US" */
    bool low_battery_alerts;
    int32_t low_battery_threshold; /* 10..50 step 5, default 20 */
    bool full_charge_alerts;
    bool fullscreen_dnd;           /* Suppress alerts & throttle polling during fullscreen games */
    bool auto_start;
    bool automatic_updates;
    bool debug_mode;
    int32_t refresh_seconds;       /* 15, 30, 60, 300 */
    int32_t popup_width;
    int32_t popup_height;
} PrPreferences;

typedef struct PrAlertEvent {
    char device_id[160];
    char display_name[128];
    int32_t level;
    bool is_full_charge;           /* false = low battery, true = 100% full charge */
} PrAlertEvent;

typedef struct PrCore PrCore;

typedef void (*PrSnapshotCallback)(void* user_data);
typedef void (*PrAlertCallback)(const PrAlertEvent* evt, void* user_data);
typedef void (*PrUpdateCallback)(const PrUpdateInfo* info, void* user_data);

/* Lifecycle & Identity */
PrCore* pr_core_create(const char* app_dir_utf8, bool preview_mode);
void    pr_core_destroy(PrCore* core);
void    pr_core_set_callbacks(PrCore* core,
                              PrSnapshotCallback on_snapshot,
                              PrAlertCallback on_alert,
                              PrUpdateCallback on_update,
                              void* user_data);
const char* pr_core_version(void);
bool    pr_core_get_data_dir(const PrCore* core, char* out_utf8, size_t out_cap);

/* Scanning & System State */
void    pr_core_request_scan(PrCore* core, bool force_now);
void    pr_core_notify_device_change(PrCore* core);
void    pr_core_set_session_locked(PrCore* core, bool locked);
bool    pr_core_is_refreshing(const PrCore* core);
int64_t pr_core_last_updated_unix_ms(const PrCore* core);
bool    pr_core_get_last_error(const PrCore* core, char* out_utf8, size_t out_cap);
bool    pr_core_is_fullscreen_busy(void);

/* Thread-Safe Snapshot Queries */
size_t  pr_core_get_devices(const PrCore* core, PrDevice* out_buf, size_t capacity);
size_t  pr_core_get_providers(const PrCore* core, PrProviderInfo* out_buf, size_t capacity);
size_t  pr_core_get_journal_devices(const PrCore* core, PrJournalDevice* out_buf, size_t capacity);
size_t  pr_core_get_history(const PrCore* core,
                            const char* canonical_id,
                            int32_t window_hours,
                            PrSample* out_buf,
                            size_t capacity);
void    pr_core_get_endurance(const PrCore* core,
                              const char* canonical_id,
                              PrEnduranceStats* out_stats);
size_t  pr_core_get_link_candidates(const PrCore* core,
                                    const char* canonical_id,
                                    PrLinkCandidate* out_buf,
                                    size_t capacity);
void    pr_core_get_catalog_stats(const PrCore* core, PrCatalogStats* out_stats);

/* Preferences & Per-Device Customization */
void    pr_core_get_preferences(const PrCore* core, PrPreferences* out_prefs);
bool    pr_core_save_preferences(PrCore* core, const PrPreferences* prefs);
bool    pr_core_set_device_alias(PrCore* core, const char* id, const char* alias_utf8);
bool    pr_core_set_device_icon(PrCore* core, const char* id, PrDeviceIcon icon);
bool    pr_core_set_device_hidden(PrCore* core, const char* id, bool hidden);
bool    pr_core_set_device_pinned(PrCore* core, const char* id, bool pinned);
bool    pr_core_set_device_threshold(PrCore* core, const char* id, int32_t threshold);
bool    pr_core_reorder_devices(PrCore* core, const char* const* ordered_ids, size_t count);
bool    pr_core_link_device(PrCore* core, const char* secondary_id, const char* primary_id);
bool    pr_core_unlink_device(PrCore* core, const char* secondary_id);

/* Startup Registration */
bool    pr_core_get_autostart(void);
bool    pr_core_set_autostart(bool enabled, const char* exe_path_utf8);

/* Diagnostics & Native Updates */
bool    pr_core_export_diagnostics(PrCore* core, char* out_path_utf8, size_t out_cap);
bool    pr_core_write_diagnose_json(PrCore* core, const char* out_path_utf8);
void    pr_core_cleanup_diagnostics(PrCore* core);
void    pr_core_get_update_info(const PrCore* core, PrUpdateInfo* out_info);
void    pr_core_check_updates_async(PrCore* core, bool auto_install);
void    pr_core_install_update_async(PrCore* core);
void    pr_core_cancel_update(PrCore* core);

#ifdef __cplusplus
}
#endif

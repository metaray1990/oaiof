#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Cross-platform C ABI for oaiof core engine (used by Windows WebView2,
 * Linux WebKit2GTK, Android JNI, and iOS Swift/WKWebView).
 *
 * All strings are UTF-8. Caller must free returned strings using oaiof_free_string().
 */

int oaiof_load_file_to_html(const char* path_utf8, char** out_html, char** out_err);
int oaiof_save_html_to_file(const char* html_utf8, const char* dst_path_utf8, char** out_err);
/* A nonempty source path preserves original document parts on edit. */
int oaiof_save_edited_html(const char* html_utf8, const char* source_path_utf8,
                           const char* dst_path_utf8, char** out_err);
int oaiof_convert_file(const char* src_path_utf8, const char* dst_path_utf8, char** out_err);
char* oaiof_compute_stats_json(const char* plain_text_utf8);
void oaiof_free_string(char* ptr);

#ifdef __cplusplus
}
#endif

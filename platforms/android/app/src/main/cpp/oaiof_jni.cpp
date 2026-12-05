#include <jni.h>
#include <string>

#include "oaiof_c_api.h"
#include "oaiof_ui_html.hpp"

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_oaiof_app_NativeBridge_getEmbeddedUiHtml(JNIEnv* env, jclass) {
    return env->NewStringUTF(oaiof::embedded_ui_html_cstr());
}

JNIEXPORT jstring JNICALL
Java_com_oaiof_app_NativeBridge_loadFileToHtml(JNIEnv* env, jclass, jstring jpath) {
    const char* path = env->GetStringUTFChars(jpath, nullptr);
    char* html = nullptr;
    char* err = nullptr;
    int rc = oaiof_load_file_to_html(path, &html, &err);
    env->ReleaseStringUTFChars(jpath, path);

    jstring res = nullptr;
    if (rc == 0 && html) {
        res = env->NewStringUTF(html);
    } else {
        std::string msg = std::string("__ERR__:") + (err ? err : "Load failed");
        res = env->NewStringUTF(msg.c_str());
    }
    oaiof_free_string(html);
    oaiof_free_string(err);
    return res;
}

JNIEXPORT jstring JNICALL
Java_com_oaiof_app_NativeBridge_saveHtmlToFile(JNIEnv* env, jclass, jstring jhtml, jstring jpath) {
    const char* html = env->GetStringUTFChars(jhtml, nullptr);
    const char* path = env->GetStringUTFChars(jpath, nullptr);
    char* err = nullptr;
    int rc = oaiof_save_html_to_file(html, path, &err);
    env->ReleaseStringUTFChars(jhtml, html);
    env->ReleaseStringUTFChars(jpath, path);

    jstring res = env->NewStringUTF(rc == 0 ? "" : (err ? err : "Save failed"));
    oaiof_free_string(err);
    return res;
}

JNIEXPORT jstring JNICALL
Java_com_oaiof_app_NativeBridge_convertFile(JNIEnv* env, jclass, jstring jsrc, jstring jdst) {
    const char* src = env->GetStringUTFChars(jsrc, nullptr);
    const char* dst = env->GetStringUTFChars(jdst, nullptr);
    char* err = nullptr;
    int rc = oaiof_convert_file(src, dst, &err);
    env->ReleaseStringUTFChars(jsrc, src);
    env->ReleaseStringUTFChars(jdst, dst);

    jstring res = env->NewStringUTF(rc == 0 ? "" : (err ? err : "Convert failed"));
    oaiof_free_string(err);
    return res;
}

} // extern "C"

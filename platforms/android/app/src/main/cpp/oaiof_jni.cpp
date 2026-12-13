#include <jni.h>
#include <android/asset_manager_jni.h>
#include <memory>
#include <string>
#include <string_view>

#include "oaiof_c_api.h"
#include "oaiof_ui_html.hpp"

namespace {
// Keep the memory-mapped asset alive for the native document worker. Only
// one font is stored in the APK, shared by all packaged ABIs.
std::unique_ptr<AAsset,decltype(&AAsset_close)> fontAsset(nullptr,AAsset_close);
// The bridge uses actual UTF-8 rather than JNI's modified UTF-8, including
// supplementary characters in filenames, formula strings and presentations.
std::string bytes(JNIEnv* env, jbyteArray source) {
    std::string result(env->GetArrayLength(source), '\0');
    env->GetByteArrayRegion(source, 0, static_cast<jsize>(result.size()),
                            reinterpret_cast<jbyte*>(result.data()));
    return result;
}
jbyteArray output(JNIEnv* env, const std::string& s) {
    auto size=static_cast<jsize>(s.size());
    auto result=env->NewByteArray(size);
    if(result) env->SetByteArrayRegion(result,0,size,reinterpret_cast<const jbyte*>(s.data()));
    return result;
}
} // namespace

namespace oaiof {
std::string_view bundled_pdf_font() {
    static const auto view=[]() -> std::string_view {
        if (!fontAsset) return {};
        auto data=static_cast<const char*>(AAsset_getBuffer(fontAsset.get()));
        if (!data) return {};
        return {data,static_cast<size_t>(AAsset_getLength(fontAsset.get()))};
    }();
    return view;
}
}

extern "C" {
JNIEXPORT jbyteArray JNICALL
Java_com_oaiof_app_NativeBridge_embeddedUi(JNIEnv* env, jobject, jobject assets) {
    if (!fontAsset) {
        auto manager=AAssetManager_fromJava(env,assets);
        if (manager) fontAsset.reset(AAssetManager_open(manager,"OaiofSans.ttf",AASSET_MODE_BUFFER));
    }
    return output(env,oaiof::embedded_ui_html_cstr());
}

JNIEXPORT jbyteArray JNICALL
Java_com_oaiof_app_NativeBridge_load(JNIEnv* env, jobject, jbyteArray file) {
    char *html=nullptr, *error=nullptr;
    int rc=oaiof_load_file_to_html(bytes(env,file).c_str(),&html,&error);
    std::string result = !rc && html ? std::string(html) :
        std::string("__ERR__:") + (error ? error : "无法打开文件");
    oaiof_free_string(html);
    oaiof_free_string(error);
    return output(env,result);
}

JNIEXPORT jbyteArray JNICALL
Java_com_oaiof_app_NativeBridge_save(JNIEnv* env,jobject,jbyteArray html,jbyteArray source,jbyteArray dest) {
    char* error=nullptr;
    int rc=oaiof_save_edited_html(bytes(env,html).c_str(),bytes(env,source).c_str(),bytes(env,dest).c_str(),&error);
    auto result=output(env,rc ? (error ? error : "无法保存文件") : "");
    oaiof_free_string(error);
    return result;
}
}

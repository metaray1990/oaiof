package com.oaiof.app

import android.annotation.SuppressLint
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.print.PrintAttributes
import android.print.PrintManager
import android.provider.OpenableColumns
import android.webkit.JavascriptInterface
import android.webkit.WebView
import android.webkit.WebViewClient
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import org.json.JSONObject
import java.io.File

object NativeBridge {
    init {
        System.loadLibrary("oaiof_android")
    }
    external fun getEmbeddedUiHtml(): String
    external fun loadFileToHtml(path: String): String
    external fun saveHtmlToFile(html: String, path: String): String
    external fun convertFile(srcPath: String, dstPath: String): String
}

class MainActivity : AppCompatActivity() {
    private lateinit var webView: WebView
    private var pendingHtmlToSave: String = ""
    private var pendingReqId: String = ""
    private var pendingTargetUriMap = mutableMapOf<String, Uri>()

    private val openDocLauncher = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { res ->
        val uri = res.data?.data ?: return@registerForActivityResult
        if (res.resultCode != Activity.RESULT_OK) return@registerForActivityResult
        val name = queryDisplayName(uri) ?: "document.docx"
        val cacheFile = File(cacheDir, name)
        contentResolver.openInputStream(uri)?.use { input ->
            cacheFile.outputStream().use { output -> input.copyTo(output) }
        }
        val html = NativeBridge.loadFileToHtml(cacheFile.absolutePath)
        if (!html.startsWith("__ERR__:")) {
            pendingTargetUriMap[cacheFile.absolutePath] = uri
            runJs("window.oaiofHost.openDocument(${JSONObject.quote(cacheFile.absolutePath)}, ${JSONObject.quote(name)}, ${JSONObject.quote(html)});")
        }
    }

    private val createDocLauncher = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { res ->
        val uri = res.data?.data ?: return@registerForActivityResult
        if (res.resultCode != Activity.RESULT_OK) return@registerForActivityResult
        val name = queryDisplayName(uri) ?: "document.docx"
        val cacheFile = File(cacheDir, name)
        val err = NativeBridge.saveHtmlToFile(pendingHtmlToSave, cacheFile.absolutePath)
        if (err.isEmpty()) {
            contentResolver.openOutputStream(uri)?.use { out ->
                cacheFile.inputStream().use { inp -> inp.copyTo(out) }
            }
            pendingTargetUriMap[cacheFile.absolutePath] = uri
            runJs("window.oaiofHost.onFileSaved(${JSONObject.quote(pendingReqId)}, ${JSONObject.quote(cacheFile.absolutePath)}, ${JSONObject.quote(name)}, true, '');")
        } else {
            runJs("window.oaiofHost.onFileSaved(${JSONObject.quote(pendingReqId)}, '', '', false, ${JSONObject.quote(err)});")
        }
    }

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        webView = WebView(this)
        webView.settings.javaScriptEnabled = true
        webView.settings.domStorageEnabled = true
        webView.addJavascriptInterface(JsBridge(), "oaiofAndroid")
        webView.webViewClient = object : WebViewClient() {
            override fun onPageFinished(view: WebView?, url: String?) {
                runJs("window.oaiofHost.setPlatformLabel('Android WebView');")
            }
        }
        setContentView(webView)
        webView.loadDataWithBaseURL("file:///android_asset/", NativeBridge.getEmbeddedUiHtml(), "text/html", "UTF-8", null)
    }

    private fun runJs(script: String) {
        runOnUiThread { webView.evaluateJavascript(script, null) }
    }

    private fun queryDisplayName(uri: Uri): String? {
        contentResolver.query(uri, null, null, null, null)?.use { cursor ->
            val idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
            if (idx >= 0 && cursor.moveToFirst()) return cursor.getString(idx)
        }
        return uri.lastPathSegment
    }

    inner class JsBridge {
        @JavascriptInterface
        fun postMessage(rawJson: String) {
            val obj = JSONObject(rawJson)
            val action = obj.optString("action")
            val reqId = obj.optString("reqId")
            runOnUiThread {
                when (action) {
                    "openDialog" -> {
                        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                            addCategory(Intent.CATEGORY_OPENABLE)
                            type = "*/*"
                        }
                        openDocLauncher.launch(intent)
                    }
                    "saveFile" -> {
                        val path = obj.optString("path")
                        val html = obj.optString("html")
                        val title = obj.optString("title", "document")
                        val forcedExt = obj.optString("forcedExt", "")
                        val isSaveAs = obj.optBoolean("isSaveAs", false)
                        if (path.isNotEmpty() && !isSaveAs && pendingTargetUriMap.containsKey(path)) {
                            val err = NativeBridge.saveHtmlToFile(html, path)
                            if (err.isEmpty()) {
                                pendingTargetUriMap[path]?.let { uri ->
                                    contentResolver.openOutputStream(uri)?.use { out ->
                                        File(path).inputStream().use { inp -> inp.copyTo(out) }
                                    }
                                }
                                runJs("window.oaiofHost.onFileSaved(${JSONObject.quote(reqId)}, ${JSONObject.quote(path)}, ${JSONObject.quote(title)}, true, '');")
                            } else {
                                runJs("window.oaiofHost.onFileSaved(${JSONObject.quote(reqId)}, '', '', false, ${JSONObject.quote(err)});")
                            }
                        } else {
                            pendingHtmlToSave = html
                            pendingReqId = reqId
                            val base = File(title).nameWithoutExtension.ifEmpty { "document" }
                            val ext = forcedExt.ifEmpty { ".docx" }
                            val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                                addCategory(Intent.CATEGORY_OPENABLE)
                                type = "*/*"
                                putExtra(Intent.EXTRA_TITLE, "$base$ext")
                            }
                            createDocLauncher.launch(intent)
                        }
                    }
                    "exportPdf" -> {
                        val pm = getSystemService(Context.PRINT_SERVICE) as PrintManager
                        val adapter = webView.createPrintDocumentAdapter("oaiof_document")
                        pm.print("oaiof Document", adapter, PrintAttributes.Builder().build())
                    }
                }
            }
        }
    }
}

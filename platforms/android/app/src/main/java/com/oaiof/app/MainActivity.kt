package com.oaiof.app

import android.annotation.SuppressLint
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.provider.OpenableColumns
import android.webkit.JavascriptInterface
import android.webkit.WebView
import android.webkit.WebViewClient
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executors

object NativeBridge {
    init { System.loadLibrary("oaiof_android") }
    external fun embeddedUi(assets: android.content.res.AssetManager): ByteArray
    external fun load(path: ByteArray): ByteArray
    external fun save(html: ByteArray, source: ByteArray, destination: ByteArray): ByteArray
}

class MainActivity : AppCompatActivity() {
    private lateinit var webView: WebView
    private val io = Executors.newSingleThreadExecutor()
    private val workspace by lazy { File(cacheDir, "oaiof-" + java.util.UUID.randomUUID()) }
    private fun workingFile(ext: String): File {
        check(workspace.isDirectory || workspace.mkdir()) { "无法创建工作目录" }
        require(ext.matches(Regex("[.][a-zA-Z0-9]{1,12}"))) { "文件扩展名无效" }
        return File(workspace, java.util.UUID.randomUUID().toString() + ext)
    }
    private data class Document(val local: File, val uri: Uri, val title: String)
    private data class Save(val id: String, val html: String, val source: Document?,
                            val title: String, val ext: String, val copy: Boolean)
    private val documents = mutableMapOf<String, Document>()
    private var picking: Save? = null
    private fun quote(s: String) = JSONObject.quote(s)
    private fun js(code: String) {
        runOnUiThread {
            if (!isFinishing && !isDestroyed) webView.evaluateJavascript("window.oaiofHost.$code", null)
        }
    }

    private fun displayName(uri: Uri): String? {
        return contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME),null,null,null)?.use {
            val i = it.getColumnIndex(OpenableColumns.DISPLAY_NAME)
            if (i >= 0 && it.moveToFirst()) it.getString(i) else null
        }
    }

    private val openPicker = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@registerForActivityResult
        io.execute {
            runCatching {
                val title = displayName(uri) ?: uri.lastPathSegment ?: error("无法确定文件名")
                val ext = title.substringAfterLast('.', "").lowercase()
                require(ext.matches(Regex("[a-z0-9]{1,12}"))) { "文件缺少可识别的扩展名" }
                val file = workingFile(".$ext")
                requireNotNull(contentResolver.openInputStream(uri)).use { input ->
                    file.outputStream().use { input.copyTo(it) }
                }
                val html = NativeBridge.load(file.path.toByteArray()).decodeToString()
                if (html.startsWith("__ERR__:")) error(html.removePrefix("__ERR__:"))
                runOnUiThread {
                    documents[file.path] = Document(file,uri,title)
                    js("openDocument(${quote(file.path)}, ${quote(title)}, ${quote(html)})")
                }
            }.onFailure { js("showError(${quote(it.message ?: "打开失败")})") }
        }
    }

    private fun copyToProvider(file: File, uri: Uri) {
        requireNotNull(contentResolver.openOutputStream(uri, "wt")) { "无法打开写入流" }.use { out ->
            file.inputStream().use { it.copyTo(out) }
            out.flush()
        }
    }

    private fun persist(request: Save, uri: Uri) = io.execute {
        val id = quote(request.id)
        runCatching {
            val title = displayName(uri) ?: request.title
            require(title.endsWith(request.ext, ignoreCase = true)) { "请选择 ${request.ext} 扩展名" }
            val file = workingFile(request.ext)
            // Keep the last known good snapshot until both serialization and
            // the provider's output stream (including close) have succeeded.
            val source = request.source
            val err = NativeBridge.save(request.html.toByteArray(),
                (source?.local?.path ?: "").toByteArray(),file.path.toByteArray()).decodeToString()
            check(err.isEmpty()) { err }
            try {
                copyToProvider(file,uri)
            } catch (failure: Exception) {
                if (source != null && source.uri == uri) runCatching { copyToProvider(source.local,uri) }
                throw failure
            }
            runOnUiThread {
                if (!request.copy) documents[file.path] = Document(file,uri,title)
                js("onFileSaved($id, ${quote(file.path)}, ${quote(title)}, true, '')")
            }
            if (request.copy) file.delete()
        }.onFailure {
            js("onFileSaved($id, '', '', false, ${quote(it.message ?: "保存失败")})")
        }
    }

    private val savePicker = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { res ->
        val request = picking ?: return@registerForActivityResult
        picking = null
        val uri = res.data?.data
        if (uri == null || res.resultCode != RESULT_OK) js("onSaveCancelled(${quote(request.id)})")
        else persist(request,uri)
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
                js("setPlatformLabel('Android WebView')")
            }
        }
        setContentView(webView)
        webView.loadDataWithBaseURL("file:///android_asset/", NativeBridge.embeddedUi(assets).decodeToString(),
            "text/html", "UTF-8", null)
        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() { js("requestClose()") }
        })
    }

    override fun onDestroy() {
        io.execute { workspace.deleteRecursively() }
        io.shutdown()
        webView.destroy()
        super.onDestroy()
    }

    inner class JsBridge {
        @JavascriptInterface
        fun postMessage(rawJson: String) {
            val obj = JSONObject(rawJson)
            runOnUiThread {
                when (obj.optString("action")) {
                    "closeWindow" -> finish()
                    "openDialog" -> openPicker.launch(arrayOf("*/*"))
                    "saveFile" -> {
                        val path = obj.optString("path")
                        val id = obj.optString("reqId")
                        val source = documents[path]
                        if (path.isNotEmpty() && source == null) {
                            js("onFileSaved(${quote(id)}, '', '', false, '请重新打开源文件')")
                            return@runOnUiThread
                        }
                        val ext = if (source != null && !obj.optBoolean("isSaveAs")) {
                            "." + source.local.extension
                        } else obj.optString("forcedExt").ifEmpty {
                            source?.local?.extension?.let { ".$it" } ?: ".docx"
                        }
                        val title = File(obj.optString("title")).nameWithoutExtension.ifEmpty { "document" } + ext
                        val req = Save(id,obj.optString("html"),source,title,ext,obj.optBoolean("exportCopy"))
                        if (source != null && !obj.optBoolean("isSaveAs") && !req.copy) {
                            persist(req,source.uri)
                        } else if (picking == null) {
                            picking = req
                            savePicker.launch(Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                                addCategory(Intent.CATEGORY_OPENABLE)
                                type = "*/*"
                                putExtra(Intent.EXTRA_TITLE,title)
                            })
                        } else js("onSaveCancelled(${quote(id)})")
                    }
                    "exportPdf" -> {
                        val pm = getSystemService(PRINT_SERVICE) as android.print.PrintManager
                        val title = obj.optString("title").ifEmpty { "oaiof" }
                        pm.print(title,webView.createPrintDocumentAdapter(title),
                            android.print.PrintAttributes.Builder().build())
                    }
                }
            }
        }
    }
}

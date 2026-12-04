package audio.hexstrain

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.util.Base64
import android.view.WindowInsets
import android.view.WindowManager
import android.webkit.JavascriptInterface
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import android.window.OnBackInvokedDispatcher
import androidx.webkit.WebViewAssetLoader
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * The HEX▲STRAIN console (the same page as the web version) runs in a WebView served from the app's assets.
 * The sound comes from the native engine (C++ with Oboe); the page drives it through the HexNative bridge.
 */
class MainActivity : Activity() {
    private lateinit var web: WebView

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val loader = WebViewAssetLoader.Builder().addPathHandler("/assets/", WebViewAssetLoader.AssetsPathHandler(this)).build()
        web = WebView(this)
        web.setBackgroundColor(Color.parseColor("#0F0A0B"))
        web.settings.apply {
            javaScriptEnabled = true
            domStorageEnabled = true
            mediaPlaybackRequiresUserGesture = false
            allowFileAccess = false
            allowContentAccess = false
            textZoom = 100
        }
        web.addJavascriptInterface(Bridge(), "HexNative")
        web.webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? = loader.shouldInterceptRequest(request.url)
            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
                val url = request.url
                if (url.host == "appassets.androidplatform.net") return false
                return try { startActivity(Intent(Intent.ACTION_VIEW, url)); true } catch (e: Exception) { true }
            }
        }
        web.setOnApplyWindowInsetsListener { v, insets ->
            val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            insets
        }
        setContentView(web)
        if (Build.VERSION.SDK_INT >= 33) {
            onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT) { moveTaskToBack(true) }
        }
        if (savedInstanceState == null) web.loadUrl("https://appassets.androidplatform.net/assets/www/index.html")
        else web.restoreState(savedInstanceState)
    }

    override fun onSaveInstanceState(outState: Bundle) { super.onSaveInstanceState(outState); web.saveState(outState) }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() { moveTaskToBack(true) }

    override fun onDestroy() { NativeAudio.shutdown(); AudioService.stop(this); web.destroy(); super.onDestroy() }

    inner class Bridge {
        private val scopeBuf = FloatArray(2048)
        private val scopeBytes = ByteBuffer.allocate(2048 * 4).order(ByteOrder.LITTLE_ENDIAN)
        private var askedNotify = false

        @JavascriptInterface fun audioInit(eco: Int): Int = NativeAudio.init(eco)
        @JavascriptInterface fun audioPost(cmds: String) = NativeAudio.post(cmds)

        @JavascriptInterface
        fun audioStart(): Boolean {
            val ok = NativeAudio.start()
            if (ok) runOnUiThread {
                if (Build.VERSION.SDK_INT >= 33 && !askedNotify &&
                    checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                    askedNotify = true
                    requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
                }
                AudioService.start(this@MainActivity)
            }
            return ok
        }

        @JavascriptInterface
        fun audioStop() { NativeAudio.stop(); runOnUiThread { AudioService.stop(this@MainActivity) } }

        @JavascriptInterface
        fun audioStatus(): String { val v = NativeAudio.status(); return if (v.size < 8) "{}" else "{\"step\":${v[0]},\"chord\":${v[1]},\"playing\":${v[2]},\"load\":${v[3]},\"peak\":${v[4]},\"xr\":${v[5]},\"rate\":${v[6]},\"buf\":${v[7]}}" }

        @JavascriptInterface
        fun audioScope(): String {
            NativeAudio.scope(scopeBuf)
            scopeBytes.clear(); scopeBytes.asFloatBuffer().put(scopeBuf)
            return Base64.encodeToString(scopeBytes.array(), Base64.NO_WRAP)
        }
    }
}

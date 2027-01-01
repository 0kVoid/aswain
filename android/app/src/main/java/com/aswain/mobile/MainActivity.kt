package com.aswain.mobile

import android.Manifest
import android.annotation.SuppressLint
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.ApplicationInfo
import android.content.pm.PackageManager
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.IBinder
import android.provider.Settings
import android.view.View
import android.view.ViewGroup
import android.webkit.CookieManager
import android.webkit.ConsoleMessage
import android.webkit.JavascriptInterface
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import android.webkit.WebChromeClient
import android.widget.FrameLayout
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import androidx.webkit.WebViewAssetLoader
import java.io.File

class MainActivity : AppCompatActivity(), AppHost {
    private lateinit var webView: WebView
    private lateinit var assetLoader: WebViewAssetLoader
    private val backend: AppBackend by lazy { (application as AswainApp).backend }
    private var serviceBound = false
    @Volatile private var uiResumed = false
    private var pendingInstallPath: String? = null

    private val authLauncher = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val token = result.data?.getStringExtra(AuthActivity.EXTRA_TOKEN) ?: ""
        val refresh = result.data?.getStringExtra(AuthActivity.EXTRA_REFRESH_TOKEN) ?: ""
        if (result.resultCode == RESULT_OK && token.isNotEmpty()) {
            backend.onAuthTokenReceived(token, refresh)
        } else {
            backend.onAuthCancelled()
        }
    }

    private val notificationPermissionLauncher = registerForActivityResult(ActivityResultContracts.RequestPermission()) { _ -> }

    private val serviceConnection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName?, binder: IBinder?) {
            val svc = (binder as? PlaybackService.LocalBinder)?.service() ?: return
            backend.attachService(svc)
        }

        override fun onServiceDisconnected(name: ComponentName?) {
            backend.attachService(null)
        }
    }

    private inner class Bridge {
        @JavascriptInterface
        fun postMessage(raw: String?) {
            if (raw.isNullOrEmpty()) return
            try {
                backend.handleMessage(raw)
            } catch (_: Exception) {
            }
        }
    }

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Drop any APK left over from a previous update; the fresh install starts clean.
        try {
            File(cacheDir, "update").deleteRecursively()
        } catch (_: Exception) {
        }
        // Android 15+ (and Samsung One UI 7+) forces edge-to-edge for targetSdk 35: draw behind the
        // system bars and inset the content ourselves so the topbar/player never sit under the clock or gesture pill.
        WindowCompat.setDecorFitsSystemWindows(window, false)

        assetLoader = WebViewAssetLoader.Builder()
            .setDomain("app.aswain.local")
            .addPathHandler("/", WebViewAssetLoader.AssetsPathHandler(this))
            .build()

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.parseColor("#07080B"))
        }
        webView = WebView(this)
        webView.setBackgroundColor(Color.parseColor("#07080B"))
        // Phone perf: force GPU layers for the WebView and drop overscroll glow / scrollbars.
        webView.setLayerType(View.LAYER_TYPE_HARDWARE, null)
        webView.overScrollMode = View.OVER_SCROLL_NEVER
        webView.isVerticalScrollBarEnabled = false
        webView.isHorizontalScrollBarEnabled = false
        webView.layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        root.addView(webView)
        setContentView(root)
        ViewCompat.setOnApplyWindowInsetsListener(root) { view, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout()
            )
            val ime = insets.getInsets(WindowInsetsCompat.Type.ime())
            view.updatePadding(
                left = bars.left,
                top = bars.top,
                right = bars.right,
                bottom = maxOf(bars.bottom, ime.bottom)
            )
            WindowInsetsCompat.CONSUMED
        }
        WindowCompat.getInsetsController(window, root).apply {
            isAppearanceLightStatusBars = false
            isAppearanceLightNavigationBars = false
        }

        if ((applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
            WebView.setWebContentsDebuggingEnabled(true)
        }

        val ws = webView.settings
        ws.javaScriptEnabled = true
        ws.domStorageEnabled = true
        ws.databaseEnabled = true
        ws.mediaPlaybackRequiresUserGesture = false
        ws.cacheMode = WebSettings.LOAD_DEFAULT
        ws.allowFileAccess = true
        ws.allowContentAccess = true
        ws.setGeolocationEnabled(false)
        ws.setSupportZoom(false)
        ws.builtInZoomControls = false
        ws.displayZoomControls = false
        ws.useWideViewPort = true
        ws.loadWithOverviewMode = false
        ws.textZoom = 100
        ws.mixedContentMode = WebSettings.MIXED_CONTENT_ALWAYS_ALLOW
        ws.userAgentString = ws.userAgentString.replace("; wv", "")
        CookieManager.getInstance().setAcceptCookie(true)
        CookieManager.getInstance().setAcceptThirdPartyCookies(webView, true)

        webView.addJavascriptInterface(Bridge(), "AsWainBridge")

        val debuggable = (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0
        webView.webChromeClient = object : WebChromeClient() {
            override fun onConsoleMessage(msg: ConsoleMessage?): Boolean {
                if (debuggable) {
                    android.util.Log.d(
                        "AswainWeb",
                        "${msg?.message()} @${msg?.sourceId()}:${msg?.lineNumber()}"
                    )
                }
                return false
            }
        }

        webView.webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(view: WebView?, request: WebResourceRequest?): WebResourceResponse? {
                val url = request?.url ?: return null
                if (url.host == "app.aswain.local") {
                    return assetLoader.shouldInterceptRequest(url)
                }
                return null
            }

            override fun shouldOverrideUrlLoading(view: WebView?, request: WebResourceRequest?): Boolean {
                val url = request?.url ?: return false
                val scheme = url.scheme ?: ""
                if (scheme == "https" && url.host == "app.aswain.local") return false
                if (scheme == "http" || scheme == "https") {
                    openExternal(url.toString())
                    return true
                }
                return true
            }
        }

        backend.host = this
        backend.setEmitter { envelopeJson ->
            runOnUiThread {
                if (!isDestroyed && !isFinishing) {
                    webView.evaluateJavascript(
                        "window.__aswainEmit && window.__aswainEmit($envelopeJson)",
                        null
                    )
                }
            }
        }

        webView.loadUrl("https://app.aswain.local/index.html")

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                webView.evaluateJavascript("(window.__aswainHandleBack && window.__aswainHandleBack()) === true") { result ->
                    if (result != "true") {
                        moveTaskToBack(true)
                    }
                }
            }
        })

        requestNotificationPermissionIfNeeded()
    }

    override fun onResume() {
        super.onResume()
        uiResumed = true
        val pending = pendingInstallPath
        if (pending != null) {
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O || packageManager.canRequestPackageInstalls()) {
                pendingInstallPath = null
                tryInstallApk(pending)
            }
        }
    }

    override fun updateTempDir(): File {
        val dir = File(cacheDir, "update")
        if (!dir.exists()) dir.mkdirs()
        return dir
    }

    override fun installUpdateApk(path: String) {
        runOnUiThread { tryInstallApk(path) }
    }

    private fun tryInstallApk(path: String) {
        val apk = File(path)
        if (!apk.exists()) return
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && !packageManager.canRequestPackageInstalls()) {
            pendingInstallPath = path
            try {
                startActivity(
                    Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:$packageName"))
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                )
            } catch (_: Exception) {
            }
            return
        }
        try {
            val uri = FileProvider.getUriForFile(this, "$packageName.fileprovider", apk)
            val intent = Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(uri, "application/vnd.android.package-archive")
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
            }
            startActivity(intent)
        } catch (_: Exception) {
            android.widget.Toast.makeText(this, "Не удалось открыть установщик", android.widget.Toast.LENGTH_SHORT).show()
        }
    }

    override fun onPause() {
        uiResumed = false
        super.onPause()
    }

    override fun onStart() {
        super.onStart()
        if (!serviceBound) {
            val intent = Intent(this, PlaybackService::class.java).setAction(PlaybackService.ACTION_LOCAL_BIND)
            serviceBound = bindService(intent, serviceConnection, Context.BIND_AUTO_CREATE)
        }
    }

    override fun onStop() {
        super.onStop()
        // Keep the service bound while the activity is in background so playback continues; unbind only on destroy.
    }

    override fun onDestroy() {
        // Do not clear the shared emitter here: a newer activity instance may already own it.
        // The emitter closure checks isDestroyed/isFinishing and is replaced on the next onCreate.
        if (backend.host === this) backend.host = null
        if (serviceBound) {
            try {
                unbindService(serviceConnection)
            } catch (_: Exception) {
            }
            serviceBound = false
        }
        backend.attachService(null)
        webView.removeJavascriptInterface("AsWainBridge")
        webView.stopLoading()
        webView.destroy()
        super.onDestroy()
    }

    private fun requestNotificationPermissionIfNeeded() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            if (ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                try {
                    notificationPermissionLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
                } catch (_: Exception) {
                }
            }
        }
    }

    override fun launchAuth() {
        try {
            authLauncher.launch(Intent(this, AuthActivity::class.java))
        } catch (_: Exception) {
            backend.onAuthCancelled()
        }
    }

    override fun clearWebViewData() {
        // Only drop SoundCloud cookies. removeAllCookies() also wiped Google's session cookies,
        // forcing the user to sign in / register again on every SoundCloud re-login.
        try {
            val cm = CookieManager.getInstance()
            val hosts = listOf(
                "https://soundcloud.com",
                "https://www.soundcloud.com",
                "https://m.soundcloud.com",
                "https://secure.soundcloud.com",
                "https://api-v2.soundcloud.com",
                "https://api.soundcloud.com"
            )
            val names = linkedSetOf("oauth_token", "oauth_refresh_token")
            for (host in hosts) {
                val cookie = try {
                    cm.getCookie(host)
                } catch (_: Exception) {
                    null
                } ?: continue
                for (part in cookie.split(';')) {
                    val name = part.substringBefore('=', "").trim()
                    if (name.isNotEmpty()) names.add(name)
                }
            }
            val expired = "Max-Age=0; Expires=Thu, 01 Jan 1970 00:00:00 GMT; Path=/"
            for (host in hosts) {
                for (name in names) {
                    try {
                        cm.setCookie(host, "$name=; $expired")
                        cm.setCookie(host, "$name=; $expired; Domain=.soundcloud.com")
                        cm.setCookie(host, "$name=; $expired; Domain=soundcloud.com")
                    } catch (_: Exception) {
                    }
                }
            }
            cm.flush()
        } catch (_: Exception) {
        }
    }

    override fun readAuthCookies(): Pair<String, String> {
        var tok = ""
        var refresh = ""
        for (host in listOf(
            "https://soundcloud.com",
            "https://www.soundcloud.com",
            "https://m.soundcloud.com",
            "https://secure.soundcloud.com"
        )) {
            val cookie = try {
                CookieManager.getInstance().getCookie(host)
            } catch (_: Exception) {
                null
            } ?: continue
            if (tok.isEmpty()) {
                Regex("(?:^|;\\s*)oauth_token=([^;]+)").find(cookie)?.groupValues?.getOrNull(1)?.let { raw ->
                    tok = decodeCookieValue(raw)
                }
            }
            if (refresh.isEmpty()) {
                Regex("(?:^|;\\s*)oauth_refresh_token=([^;]+)").find(cookie)?.groupValues?.getOrNull(1)?.let { raw ->
                    refresh = decodeCookieValue(raw)
                }
            }
            if (tok.isNotEmpty() && refresh.isNotEmpty()) break
        }
        return Pair(tok, refresh)
    }

    private fun decodeCookieValue(raw: String): String {
        var t = raw.trim().trim('"')
        if (t.contains('%')) {
            try {
                t = java.net.URLDecoder.decode(t, "UTF-8")
            } catch (_: Exception) {
            }
        }
        return t.trim().trim('"')
    }

    override fun openExternal(url: String) {
        try {
            startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
        } catch (_: Exception) {
        }
    }

    override fun copyToClipboard(text: String) {
        try {
            val cm = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
            cm.setPrimaryClip(ClipData.newPlainText("aswain", text))
        } catch (_: Exception) {
        }
    }

    override fun clearWebCache() {
        runOnUiThread {
            webView.clearCache(true)
            webView.clearHistory()
        }
    }

    override fun appVersionName(): String = try {
        packageManager.getPackageInfo(packageName, 0).versionName ?: ""
    } catch (_: Exception) {
        ""
    }

    override fun isUiVisible(): Boolean = uiResumed
}

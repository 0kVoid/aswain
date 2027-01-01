package com.aswain.mobile

import android.annotation.SuppressLint
import android.content.Intent
import android.graphics.Color
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.Message
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.webkit.CookieManager
import android.webkit.WebChromeClient
import android.webkit.WebResourceRequest
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import androidx.activity.OnBackPressedCallback
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import java.net.URLDecoder

/**
 * In-app SoundCloud sign-in. SoundCloud stores the session in the oauth_token cookie; on the
 * mobile site it is host-only for m.soundcloud.com, so every SoundCloud host is checked. The token
 * is returned to MainActivity and validated against /me by the backend.
 *
 * Provider buttons (Google, etc.) open a popup via window.open(). Android WebView only creates
 * that window when multiple-window support is enabled and onCreateWindow() supplies a WebView,
 * otherwise the tap silently does nothing.
 */
class AuthActivity : AppCompatActivity() {
    private lateinit var root: LinearLayout
    private lateinit var webView: WebView
    private val popups = ArrayList<WebView>()
    private val pollHandler = Handler(Looper.getMainLooper())
    private var finished = false
    // Tokens already present when the login screen opens usually belong to an expired/stale web
    // session. Picking one of those up immediately closed the login screen before the user could
    // finish, which is why signing in used to need several attempts. Only a freshly issued token
    // (different from every pre-existing cookie) is returned.
    private val staleTokens = HashSet<String>()

    private val poller = object : Runnable {
        override fun run() {
            if (finished) return
            checkCookies()
            pollHandler.postDelayed(this, 400)
        }
    }

    private fun activeWebView(): WebView = popups.lastOrNull() ?: webView

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowCompat.setDecorFitsSystemWindows(window, false)

        root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.parseColor("#0B0A09"))
            layoutParams = ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        }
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

        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(Color.parseColor("#121110"))
            setPadding(28, 18, 20, 18)
        }
        val title = TextView(this).apply {
            text = "SoundCloud"
            setTextColor(Color.parseColor("#F2EFEA"))
            textSize = 17f
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val cancel = Button(this).apply {
            text = if (resources.configuration.locales[0].language == "ru") "Отмена" else "Cancel"
            setTextColor(Color.parseColor("#FF8A5C"))
            setBackgroundColor(Color.TRANSPARENT)
            setOnClickListener { finishCancelled() }
        }
        bar.addView(title)
        bar.addView(cancel)
        root.addView(bar)

        webView = WebView(this).apply {
            setBackgroundColor(Color.parseColor("#0B0A09"))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        root.addView(webView)
        setContentView(root)
        WindowCompat.getInsetsController(window, root).apply {
            isAppearanceLightStatusBars = false
            isAppearanceLightNavigationBars = false
        }

        CookieManager.getInstance().setAcceptCookie(true)
        // Drop leftover SoundCloud session cookies before opening the sign-in page.
        // A stale session (e.g. `_soundcloud_session` on api-auth after sign-out) makes
        // m.soundcloud.com/signin bounce to /signin/post-signin-redirect and spin there
        // forever instead of showing the login / registration form.
        WebAuthCookies.clearSoundCloudCookies()
        snapshotInitialTokens()
        configure(webView)
        webView.loadUrl(intent.getStringExtra(EXTRA_START_URL) ?: "https://soundcloud.com/signin")

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (popups.isNotEmpty()) closePopup(popups.last())
                else finishCancelled()
            }
        })
    }

    private fun configure(view: WebView) {
        CookieManager.getInstance().setAcceptThirdPartyCookies(view, true)
        view.settings.apply {
            javaScriptEnabled = true
            domStorageEnabled = true
            databaseEnabled = true
            useWideViewPort = true
            loadWithOverviewMode = true
            setSupportMultipleWindows(true)
            javaScriptCanOpenWindowsAutomatically = true
            // SoundCloud rejects the default WebView UA ("; wv") on its web-auth flow, so present as regular Chrome.
            userAgentString = "Mozilla/5.0 (Linux; Android 14; CPH2385) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36"
        }
        view.webChromeClient = object : WebChromeClient() {
            override fun onCreateWindow(v: WebView?, isDialog: Boolean, isUserGesture: Boolean, resultMsg: Message?): Boolean {
                if (finished) return false
                val popup = WebView(this@AuthActivity).apply {
                    setBackgroundColor(Color.parseColor("#0B0A09"))
                }
                configure(popup)
                val previous = activeWebView()
                previous.visibility = View.GONE
                popups.add(popup)
                root.addView(popup, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
                val transport = resultMsg?.obj as? WebView.WebViewTransport
                if (transport == null) {
                    closePopup(popup)
                    return false
                }
                transport.webView = popup
                resultMsg.sendToTarget()
                return true
            }

            override fun onCloseWindow(window: WebView?) {
                if (window != null) closePopup(window)
            }
        }
        view.webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(v: WebView?, request: WebResourceRequest?): Boolean {
                val url = request?.url?.toString() ?: return false
                checkUrlForToken(url)
                return false
            }

            override fun onPageFinished(v: WebView?, url: String?) {
                super.onPageFinished(v, url)
                // The mobile site exposes oauth_token to document.cookie; read it as a fallback.
                v?.evaluateJavascript(
                    "(function(){try{var m=/(?:^|;\\s*)oauth_token=([^;]+)/.exec(document.cookie);return m?decodeURIComponent(m[1]):''}catch(e){return ''}})()"
                ) { js ->
                    val token = sanitizeExtractedToken(js)
                    if (token.isNotEmpty() && !staleTokens.contains(token)) finishWithToken(token)
                }
                checkCookies()
            }
        }
    }

    private fun closePopup(popup: WebView) {
        if (finished) return
        if (!popups.remove(popup)) return
        root.removeView(popup)
        popup.stopLoading()
        popup.destroy()
        activeWebView().visibility = View.VISIBLE
    }

    override fun onResume() {
        super.onResume()
        pollHandler.postDelayed(poller, 600)
    }

    override fun onPause() {
        pollHandler.removeCallbacks(poller)
        flushCookies()
        super.onPause()
    }

    private fun flushCookies() {
        try {
            CookieManager.getInstance().flush()
        } catch (_: Exception) {
        }
    }

    override fun onDestroy() {
        finished = true
        pollHandler.removeCallbacks(poller)
        flushCookies()
        for (popup in popups) {
            popup.stopLoading()
            popup.destroy()
        }
        popups.clear()
        if (::webView.isInitialized) {
            webView.stopLoading()
            webView.destroy()
        }
        super.onDestroy()
    }

    private fun cookieHosts(): List<String> = listOf(
        "https://soundcloud.com",
        "https://www.soundcloud.com",
        "https://m.soundcloud.com",
        "https://secure.soundcloud.com"
    )

    private fun decodeCookieToken(raw: String): String {
        var t = raw.trim().trim('"')
        if (t.contains('%')) {
            try {
                t = URLDecoder.decode(t, "UTF-8")
            } catch (_: Exception) {
            }
        }
        return t.trim().trim('"')
    }

    private fun sanitizeExtractedToken(js: String?): String {
        var token = js?.trim() ?: return ""
        if (token == "null" || token == "undefined") return ""
        // evaluateJavascript returns a JSON-encoded string (quoted).
        if (token.length >= 2 && token.startsWith("\"") && token.endsWith("\"")) {
            token = token.substring(1, token.length - 1)
        }
        return decodeCookieToken(token)
    }

    private fun tokensFromCookies(): List<String> {
        val out = ArrayList<String>()
        for (host in cookieHosts()) {
            val cookie = try {
                CookieManager.getInstance().getCookie(host)
            } catch (_: Exception) {
                null
            } ?: continue
            val m = Regex("(?:^|;\\s*)oauth_token=([^;]+)").find(cookie) ?: continue
            val token = decodeCookieToken(m.groupValues[1])
            if (token.isNotEmpty() && !out.contains(token)) out.add(token)
        }
        return out
    }

    private fun snapshotInitialTokens() {
        staleTokens.addAll(tokensFromCookies())
    }

    private fun checkCookies() {
        if (finished) return
        val fresh = tokensFromCookies().firstOrNull { !staleTokens.contains(it) }
        if (!fresh.isNullOrEmpty()) {
            finishWithToken(fresh)
        }
    }

    private fun checkUrlForToken(url: String) {
        if (finished) return
        val m = Regex("[?#&](?:oauth_token|access_token)=([^&#]+)").find(url) ?: return
        val token = decodeCookieToken(m.groupValues[1])
        if (token.isNotEmpty()) finishWithToken(token)
    }

    private fun refreshTokenFromCookies(): String {
        for (host in cookieHosts()) {
            val cookie = try {
                CookieManager.getInstance().getCookie(host)
            } catch (_: Exception) {
                null
            } ?: continue
            val m = Regex("(?:^|;\\s*)oauth_refresh_token=([^;]+)").find(cookie) ?: continue
            val token = decodeCookieToken(m.groupValues[1])
            if (token.isNotEmpty()) return token
        }
        return ""
    }

    private fun finishWithToken(token: String) {
        if (finished) return
        finished = true
        pollHandler.removeCallbacks(poller)
        val refresh = refreshTokenFromCookies()
        // Persist Google + SoundCloud cookies to disk before the login WebView goes away.
        flushCookies()
        setResult(
            RESULT_OK,
            Intent()
                .putExtra(EXTRA_TOKEN, token)
                .putExtra(EXTRA_REFRESH_TOKEN, refresh)
        )
        finish()
    }

    private fun finishCancelled() {
        if (finished) return
        finished = true
        pollHandler.removeCallbacks(poller)
        flushCookies()
        setResult(RESULT_CANCELED)
        finish()
    }

    companion object {
        const val EXTRA_TOKEN = "oauth_token"
        const val EXTRA_REFRESH_TOKEN = "oauth_refresh_token"
        const val EXTRA_START_URL = "start_url"
    }
}

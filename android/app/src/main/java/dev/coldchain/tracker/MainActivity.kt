package dev.coldchain.tracker

import android.annotation.SuppressLint
import android.app.Activity
import android.graphics.Bitmap
import android.graphics.Color
import android.net.Uri
import android.net.http.SslError
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.webkit.SslErrorHandler
import android.webkit.WebChromeClient
import android.webkit.WebResourceError
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher

class MainActivity : Activity() {
    private lateinit var webView: WebView
    private lateinit var progressBar: ProgressBar
    private lateinit var errorPanel: LinearLayout
    private lateinit var errorTitle: TextView
    private lateinit var errorDetail: TextView
    private lateinit var retryButton: Button

    private var trustedUrl: String? = null
    private var trustedHost: String? = null
    private var mainFrameFailed = false
    private var backCallback: OnBackInvokedCallback? = null

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val configured = getString(R.string.web_url).trim()
        val parsed = Uri.parse(configured)
        val valid = parsed.scheme.equals("https", ignoreCase = true) && !parsed.host.isNullOrBlank()
        if (valid) {
            trustedUrl = configured
            trustedHost = parsed.host
        }

        val root = FrameLayout(this)
        root.setBackgroundColor(Color.WHITE)
        applySystemBarInsets(root)

        webView = WebView(this)
        with(webView.settings) {
            javaScriptEnabled = true
            domStorageEnabled = true
            allowFileAccess = false
            allowContentAccess = false
            mixedContentMode = WebSettings.MIXED_CONTENT_NEVER_ALLOW
            useWideViewPort = true
            loadWithOverviewMode = true
        }

        progressBar = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            visibility = View.GONE
        }

        errorPanel = buildErrorPanel()

        root.addView(
            webView,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )
        root.addView(
            progressBar,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                dp(3),
                Gravity.TOP,
            ),
        )
        root.addView(
            errorPanel,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )

        setContentView(root)
        configureBackNavigation()
        configureWebView()

        val initialUrl = trustedUrl
        if (initialUrl != null) {
            loadTrustedPage(initialUrl)
        } else {
            showError(
                title = "未配置受信任的页面地址",
                detail = "请使用 -PwebUrl=https://... 重新构建应用。",
                allowRetry = false,
            )
        }
    }

    private fun buildErrorPanel(): LinearLayout {
        val density = resources.displayMetrics.density
        val pad = (24 * density).toInt()
        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(Color.WHITE)
            setPadding(pad, pad, pad, pad)
            visibility = View.GONE
        }

        errorTitle = TextView(this).apply {
            textSize = 18f
            setTextColor(Color.rgb(23, 32, 42))
            gravity = Gravity.CENTER
        }
        errorDetail = TextView(this).apply {
            textSize = 14f
            setTextColor(Color.rgb(92, 107, 122))
            gravity = Gravity.CENTER
            setPadding(0, dp(12), 0, dp(24))
        }
        retryButton = Button(this).apply {
            text = "重试"
            setOnClickListener {
                val url = trustedUrl ?: return@setOnClickListener
                val current = webView.url?.let { Uri.parse(it) }
                if (current != null && isTrustedUri(current)) {
                    mainFrameFailed = false
                    hideError()
                    webView.reload()
                } else {
                    loadTrustedPage(url)
                }
            }
        }

        panel.addView(errorTitle)
        panel.addView(errorDetail)
        panel.addView(retryButton)
        return panel
    }

    private fun configureWebView() {
        webView.webChromeClient = object : WebChromeClient() {
            override fun onProgressChanged(view: WebView?, newProgress: Int) {
                progressBar.progress = newProgress
                progressBar.visibility = if (newProgress in 1..99) View.VISIBLE else View.GONE
            }
        }

        webView.webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(view: WebView?, request: WebResourceRequest?): Boolean {
                val uri = request?.url ?: return true
                return !isTrustedUri(uri)
            }

            override fun onPageStarted(view: WebView?, url: String?, favicon: Bitmap?) {
                val uri = if (url != null) Uri.parse(url) else null
                if (uri == null || !isTrustedUri(uri)) {
                    mainFrameFailed = true
                    view?.stopLoading()
                    showError(
                        title = "已阻止不受信任的地址",
                        detail = "仅允许加载已配置的 HTTPS 页面。",
                        allowRetry = trustedUrl != null,
                    )
                    return
                }
                mainFrameFailed = false
                hideError()
                progressBar.visibility = View.VISIBLE
            }

            override fun onPageFinished(view: WebView?, url: String?) {
                progressBar.visibility = View.GONE
                if (!mainFrameFailed) {
                    webView.visibility = View.VISIBLE
                    errorPanel.visibility = View.GONE
                }
                syncBackCallback()
            }

            override fun onReceivedError(
                view: WebView?,
                request: WebResourceRequest?,
                error: WebResourceError?,
            ) {
                if (request?.isForMainFrame != true) return
                mainFrameFailed = true
                val code = error?.errorCode ?: -1
                val desc = error?.description?.toString().orEmpty().ifBlank { "网络连接失败" }
                showError(
                    title = "页面加载失败",
                    detail = "$desc (code=$code)",
                    allowRetry = trustedUrl != null,
                )
            }

            override fun onReceivedHttpError(
                view: WebView?,
                request: WebResourceRequest?,
                errorResponse: WebResourceResponse?,
            ) {
                if (request?.isForMainFrame != true) return
                mainFrameFailed = true
                val status = errorResponse?.statusCode ?: 0
                val reason = errorResponse?.reasonPhrase.orEmpty().ifBlank { "服务返回异常状态" }
                showError(
                    title = "服务暂不可用",
                    detail = "HTTP $status · $reason",
                    allowRetry = trustedUrl != null,
                )
            }

            override fun onReceivedSslError(
                view: WebView?,
                handler: SslErrorHandler?,
                error: SslError?,
            ) {
                handler?.cancel()
                mainFrameFailed = true
                val primary = error?.primaryError ?: -1
                showError(
                    title = "HTTPS 证书校验失败",
                    detail = "已中止加载以保护连接安全 (ssl=$primary)",
                    allowRetry = trustedUrl != null,
                )
            }
        }
    }

    private fun isTrustedUri(uri: Uri): Boolean {
        val host = trustedHost ?: return false
        return uri.scheme.equals("https", ignoreCase = true) &&
            uri.host.equals(host, ignoreCase = true)
    }

    private fun loadTrustedPage(url: String) {
        mainFrameFailed = false
        hideError()
        webView.loadUrl(url)
    }

    private fun showError(title: String, detail: String, allowRetry: Boolean) {
        progressBar.visibility = View.GONE
        webView.visibility = View.GONE
        errorTitle.text = title
        errorDetail.text = detail
        retryButton.visibility = if (allowRetry) View.VISIBLE else View.GONE
        errorPanel.visibility = View.VISIBLE
    }

    private fun hideError() {
        errorPanel.visibility = View.GONE
        webView.visibility = View.VISIBLE
    }

    private fun applySystemBarInsets(view: View) {
        view.setOnApplyWindowInsetsListener { target, insets ->
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                val bars = insets.getInsets(
                    WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout(),
                )
                target.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            } else {
                @Suppress("DEPRECATION")
                target.setPadding(
                    insets.systemWindowInsetLeft,
                    insets.systemWindowInsetTop,
                    insets.systemWindowInsetRight,
                    insets.systemWindowInsetBottom,
                )
            }
            insets
        }
    }

    private fun configureBackNavigation() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            backCallback = OnBackInvokedCallback {
                if (webView.canGoBack()) {
                    webView.goBack()
                }
            }
        }
    }

    private fun syncBackCallback() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            val callback = backCallback ?: return
            onBackInvokedDispatcher.unregisterOnBackInvokedCallback(callback)
            if (webView.canGoBack()) {
                onBackInvokedDispatcher.registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                    callback,
                )
            }
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU && webView.canGoBack()) {
            webView.goBack()
            return
        }
        @Suppress("DEPRECATION")
        super.onBackPressed()
    }

    override fun onResume() {
        super.onResume()
        webView.onResume()
    }

    override fun onPause() {
        webView.onPause()
        super.onPause()
    }

    override fun onDestroy() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            backCallback?.let { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it) }
        }
        webView.destroy()
        super.onDestroy()
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()
}

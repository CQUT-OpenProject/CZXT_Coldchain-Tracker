package dev.coldchain.tracker

import android.annotation.SuppressLint
import android.graphics.Bitmap
import android.graphics.Color
import android.net.Uri
import android.net.http.SslError
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.webkit.RenderProcessGoneDetail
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
import androidx.activity.ComponentActivity
import androidx.activity.OnBackPressedCallback
import androidx.activity.enableEdgeToEdge
import androidx.core.net.toUri
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat

class MainActivity : ComponentActivity() {
    private lateinit var root: FrameLayout
    private val back = object : OnBackPressedCallback(false) {
        override fun handleOnBackPressed() = webView.goBack()
    }
    private lateinit var webView: WebView
    private lateinit var progressBar: ProgressBar
    private lateinit var errorPanel: LinearLayout
    private lateinit var errorTitle: TextView
    private lateinit var errorDetail: TextView
    private lateinit var retryButton: Button

    private var trustedUrl: String? = null
    private var trustedOrigin: Origin? = null
    private var mainFrameFailed = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val configured = getString(R.string.web_url).trim()
        trustedOrigin = httpsOrigin(configured)
        if (trustedOrigin != null) trustedUrl = configured
        enableEdgeToEdge()
        root = FrameLayout(this)
        root.setBackgroundColor(Color.WHITE)
        applySystemBarInsets(root)

        progressBar = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            visibility = View.GONE
        }

        errorPanel = buildErrorPanel()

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
        onBackPressedDispatcher.addCallback(this, back)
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
                loadTrustedPage(url)
            }
        }

        panel.addView(errorTitle)
        panel.addView(errorDetail)
        panel.addView(retryButton)
        return panel
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun configureWebView() {
        webView = WebView(this)
        root.addView(webView, 0)
        with(webView.settings) {
            javaScriptEnabled = true
            domStorageEnabled = true
            allowFileAccess = false
            allowContentAccess = false
            mixedContentMode = WebSettings.MIXED_CONTENT_NEVER_ALLOW
        }
        webView.webChromeClient = object : WebChromeClient() {
            override fun onProgressChanged(view: WebView?, newProgress: Int) {
                progressBar.progress = newProgress
                progressBar.visibility = if (newProgress in 1..99) View.VISIBLE else View.GONE
            }
        }

        webView.webViewClient = object : WebViewClient() {
            override fun onRenderProcessGone(view: WebView, detail: RenderProcessGoneDetail): Boolean {
                if (view !== webView) return true
                destroyBrowser()
                configureWebView()
                showError("页面进程已退出", "重试将重新读取设备状态。", true)
                return true
            }

            override fun doUpdateVisitedHistory(view: WebView, url: String?, isReload: Boolean) {
                back.isEnabled = view.canGoBack()
            }

            override fun shouldInterceptRequest(
                view: WebView,
                request: WebResourceRequest,
            ): WebResourceResponse? {
                if (isTrustedUri(request.url)) return null
                return WebResourceResponse("text/plain", "utf-8", 403, "Blocked", emptyMap(), null)
            }

            override fun shouldOverrideUrlLoading(view: WebView?, request: WebResourceRequest?): Boolean {
                val uri = request?.url ?: return true
                return !isTrustedUri(uri)
            }

            override fun onPageStarted(view: WebView?, url: String?, favicon: Bitmap?) {
                val uri = if (url != null) url.toUri() else null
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
                back.isEnabled = webView.canGoBack()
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
        return trustedOrigin != null && httpsOrigin(uri.toString()) == trustedOrigin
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
        ViewCompat.setOnApplyWindowInsetsListener(view) { target, insets ->
            val mask = WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout()
            val bars = insets.getInsets(mask)
            target.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            insets.inset(bars.left, bars.top, bars.right, bars.bottom)
        }
    }

    override fun onResume() {
        super.onResume()
        webView.onResume()
    }

    override fun onPause() {
        webView.onPause()
        super.onPause()
    }

    private fun destroyBrowser() {
        back.isEnabled = false
        root.removeView(webView)
        webView.destroy()
    }

    override fun onDestroy() {
        destroyBrowser()
        super.onDestroy()
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()
}

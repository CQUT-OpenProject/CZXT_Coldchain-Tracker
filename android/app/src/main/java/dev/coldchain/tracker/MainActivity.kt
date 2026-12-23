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

/**
 * 冷链监控移动端主界面（原生 WebView 容器）。
 *
 * 安全与稳定性设计：
 * 1. 同源白名单限制：仅允许加载构建期通过 -PwebUrl 注入的受信任 HTTPS 源，拦截一切外部跳转和子资源请求。
 * 2. 禁用本地文件/内容访问与混合内容，遇到 SSL 证书错误直接中止加载。
 * 3. 容错恢复：捕获 WebView 渲染进程异常退出（onRenderProcessGone），销毁旧实例并重建，引导用户一键重试。
 */
class MainActivity : ComponentActivity() {
    private lateinit var root: FrameLayout
    private val backCallback = object : OnBackPressedCallback(false) {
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

        // 校验构建期注入的页面地址必须为合法 HTTPS 源
        val configuredUrl = getString(R.string.web_url).trim()
        trustedOrigin = httpsOrigin(configuredUrl)
        if (trustedOrigin != null) {
            trustedUrl = configuredUrl
        }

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
        onBackPressedDispatcher.addCallback(this, backCallback)
        configureWebView()

        val initialUrl = trustedUrl
        if (initialUrl != null) {
            loadTrustedPage(initialUrl)
        } else {
            showError(
                title = "未配置受信任的页面地址",
                detail = "请使用 -PwebUrl=https://... 重新构建应用。",
            )
        }
    }

    // 构建居中错误提示面板（含一键重试按钮）
    private fun buildErrorPanel(): LinearLayout {
        val pad = dp(24)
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

    // 创建并加固 WebView 实例（仅开启 React 看板所需的 JS 与 DOM Storage，禁用文件访问与混合内容）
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

        webView.webViewClient = TrackerClient()
    }

    private inner class TrackerClient : WebViewClient() {
        // 渲染进程异常崩溃时自动清理并重建 WebView，防止应用直接闪退或白屏卡死
        override fun onRenderProcessGone(view: WebView, detail: RenderProcessGoneDetail): Boolean {
            if (view !== webView) return true
            destroyBrowser()
            configureWebView()
            showError("页面进程已退出", "重试将重新读取设备状态。")
            return true
        }

        override fun doUpdateVisitedHistory(view: WebView, url: String?, isReload: Boolean) {
            backCallback.isEnabled = view.canGoBack()
        }

        // 拦截所有非受信任同源的子资源请求，直接返回 403
        override fun shouldInterceptRequest(
            view: WebView,
            request: WebResourceRequest,
        ): WebResourceResponse? {
            if (isTrustedUri(request.url)) return null
            return WebResourceResponse("text/plain", "utf-8", 403, "Blocked", emptyMap(), null)
        }

        // 禁止主框架导航跳转到外部非同源地址
        override fun shouldOverrideUrlLoading(view: WebView?, request: WebResourceRequest?): Boolean {
            val uri = request?.url ?: return true
            return !isTrustedUri(uri)
        }

        override fun onPageStarted(view: WebView?, url: String?, favicon: Bitmap?) {
            val uri = url?.toUri()
            if (uri == null || !isTrustedUri(uri)) {
                view?.stopLoading()
                showError(
                    title = "已阻止不受信任的地址",
                    detail = "仅允许加载已配置的 HTTPS 页面。",
                )
                return
            }
            hideError()
            progressBar.visibility = View.VISIBLE
        }

        override fun onPageFinished(view: WebView?, url: String?) {
            progressBar.visibility = View.GONE
            if (!mainFrameFailed) hideError()
            backCallback.isEnabled = webView.canGoBack()
        }

        override fun onReceivedError(
            view: WebView?,
            request: WebResourceRequest?,
            error: WebResourceError?,
        ) {
            if (request?.isForMainFrame != true) return
            val code = error?.errorCode ?: -1
            val desc = error?.description?.toString().orEmpty().ifBlank { "网络连接失败" }
            showError(
                title = "页面加载失败",
                detail = "$desc (code=$code)",
            )
        }

        override fun onReceivedHttpError(
            view: WebView?,
            request: WebResourceRequest?,
            errorResponse: WebResourceResponse?,
        ) {
            if (request?.isForMainFrame != true) return
            val status = errorResponse?.statusCode ?: 0
            val reason = errorResponse?.reasonPhrase.orEmpty().ifBlank { "服务返回异常状态" }
            showError(
                title = "服务暂不可用",
                detail = "HTTP $status · $reason",
            )
        }

        // 严禁忽略证书校验错误：强制调用 handler.cancel() 中止连接
        override fun onReceivedSslError(
            view: WebView?,
            handler: SslErrorHandler?,
            error: SslError?,
        ) {
            handler?.cancel()
            val primary = error?.primaryError ?: -1
            showError(
                title = "HTTPS 证书校验失败",
                detail = "已中止加载以保护连接安全 (ssl=$primary)",
            )
        }
    }

    private fun isTrustedUri(uri: Uri): Boolean {
        return trustedOrigin != null && httpsOrigin(uri.toString()) == trustedOrigin
    }

    private fun loadTrustedPage(url: String) {
        hideError()
        webView.loadUrl(url)
    }

    private fun showError(title: String, detail: String) {
        mainFrameFailed = true
        progressBar.visibility = View.GONE
        webView.visibility = View.GONE
        errorTitle.text = title
        errorDetail.text = detail
        retryButton.visibility = if (trustedUrl != null) View.VISIBLE else View.GONE
        errorPanel.visibility = View.VISIBLE
    }

    private fun hideError() {
        mainFrameFailed = false
        errorPanel.visibility = View.GONE
        webView.visibility = View.VISIBLE
    }

    // 适配全面屏状态栏、导航栏与刘海屏安全区边距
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
        backCallback.isEnabled = false
        root.removeView(webView)
        webView.destroy()
    }

    override fun onDestroy() {
        destroyBrowser()
        super.onDestroy()
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()
}

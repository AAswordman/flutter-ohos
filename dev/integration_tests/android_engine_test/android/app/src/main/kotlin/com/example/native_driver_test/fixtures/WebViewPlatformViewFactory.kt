@file:Suppress("PackageName")

package com.example.android_engine_test.fixtures

import android.content.Context
import android.os.Trace
import android.view.View
import android.webkit.WebView
import io.flutter.plugin.platform.PlatformView
import io.flutter.plugin.platform.PlatformViewFactory

class WebViewPlatformViewFactory : PlatformViewFactory(null) {
    override fun create(context: Context, viewId: Int, args: Any?): PlatformView {
        Trace.beginSection("WebView.create")
        val browser = try {
            WebView(context)
        } finally {
            Trace.endSection()
        }
        browser.loadDataWithBaseURL(
            null,
            """<meta name="viewport" content="width=device-width">
               <style>body{margin:0;background:#e7effc}div{padding:16px;border:1px solid #778}
               main{animation:move 2s infinite alternate linear}
               @keyframes move{to{transform:translateY(-1200px)}}</style>
               <main>${(1..500).joinToString("") { "<div>Row $it</div>" }}</main>""",
            "text/html", "UTF-8", null
        )
        return object : PlatformView {
            override fun getView(): View = browser

            override fun dispose() = browser.destroy()
        }
    }
}

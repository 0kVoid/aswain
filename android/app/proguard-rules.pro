# Keep default rules; WebView JavaScript bridge uses @JavascriptInterface annotations.
-keepclassmembers class com.aswain.mobile.** {
    @android.webkit.JavascriptInterface <methods>;
}

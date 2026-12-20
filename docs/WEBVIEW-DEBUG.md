# Inspecting an app's WebView (Chrome DevTools)

Android opens a WebView to DevTools only when the app calls `WebView.setWebContentsDebuggingEnabled(true)` or the build is debuggable. apklayer is a
release build, so pages like Play services' sign-in (MinuteMaid) cannot be inspected by default. The JVM property `apklayer.webview.debug` turns it on
for every WebView of an app's processes (`ShadowHostWebViewFactory`):

```sh
apklayer config set jvm-options "-Dapklayer.webview.debug=true" --app com.google.android.gms   # from the app's next start
apklayer run com.android.vending                                                                # open the page
grep "WebView debugging on" ~/.local/state/apklayer/default/app-com.google.android.gms.ui.log   # the socket's name
```

Chromium listens on the abstract Unix socket `@webview_devtools_remote_<pid>` and accepts its own uid: the desktop user's connections pass because the
preload library reports a peer's desktop ids as the app uid (`bridge/native/peer_cred.c`). Make it a local TCP port and open it in Chrome:

```sh
socat TCP-LISTEN:9222,bind=127.0.0.1,fork ABSTRACT-CONNECT:webview_devtools_remote_<pid>
# chrome://inspect → Configure… → localhost:9222, or http://localhost:9222/json for the page list
```

From another machine, forward the port over SSH (`ssh -L 9222:127.0.0.1:9222 host`). Turn it off afterwards:
`apklayer config unset jvm-options --app com.google.android.gms`. DevTools sees everything on the page (cookies, typed text): do not leave it on.

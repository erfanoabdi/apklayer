package hello.wvprobe;

import android.app.Activity;
import android.os.Bundle;
import android.webkit.WebView;
import android.webkit.WebViewClient;

/** Creates a WebView of the provider, runs JavaScript in a page and reads the cookie the page set through CookieManager. */
public class Main extends Activity {
    private static final String BASE = "https://probe.example/";
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        showWebView(this, false);
    }

    private void showWebView(android.content.Context context, boolean changedConfiguration) {
        try {
            WebView view = new WebView(context);
            System.out.println("[wv] created " + view.getClass().getName() + " userAgent=" + view.getSettings().getUserAgentString());
            view.getSettings().setJavaScriptEnabled(true);
            view.setWebViewClient(new WebViewClient() {
                private boolean completed;
                @Override public boolean onRenderProcessGone(WebView v, android.webkit.RenderProcessGoneDetail detail) {
                    System.out.println("[wv] render process gone: didCrash=" + detail.didCrash() + " priorityAtExit=" + detail.rendererPriorityAtExit());
                    return true;
                }
                @Override public void onPageFinished(WebView v, String url) {
                    if (completed) return;
                    completed = true;
                    System.out.println("[wv] page finished " + url);
                    // a cookie the page sets is the app's CookieManager's (the provider's store, as on a device: sign-in flows read it there)
                    v.evaluateJavascript("document.cookie = 'probe=1; path=/'; 1+1", value -> {
                        // the page's cookie reaches the browser process's store over a pipe of its own, not the one that carried this result: the first
                        // getCookie can still see nothing (3 of 4 runs on the x86 PC); asked again for up to 5 s
                        String cookie = android.webkit.CookieManager.getInstance().getCookie(BASE);
                        for (int i = 0; (cookie == null || !cookie.contains("probe=1")) && i < 50; i++) {
                            try { Thread.sleep(100); } catch (InterruptedException e) { break; }
                            cookie = android.webkit.CookieManager.getInstance().getCookie(BASE);
                        }
                        if (cookie == null || !cookie.contains("probe=1")) { System.out.println("[wv] FAIL cookie set by the page not in CookieManager: " + cookie); return; }
                        if (!changedConfiguration && System.getProperty("hello.wvinput") == null && System.getProperty("hello.wvgpu") == null) {
                            // A new ResourcesImpl must retain the registered provider assets.
                            // Exercise this through another real WebView, without depending on
                            // resource IDs/names from a particular Chromium release.
                            android.content.res.Configuration config = new android.content.res.Configuration(getResources().getConfiguration());
                            config.orientation = config.orientation == android.content.res.Configuration.ORIENTATION_LANDSCAPE
                                    ? android.content.res.Configuration.ORIENTATION_PORTRAIT : android.content.res.Configuration.ORIENTATION_LANDSCAPE;
                            android.view.ContextThemeWrapper changed = new android.view.ContextThemeWrapper(Main.this, android.R.style.Theme_Material_Light_NoActionBar);
                            changed.applyOverrideConfiguration(config);
                            System.out.println("[wv] checking changed configuration resources");
                            showWebView(changed, true);
                            v.destroy();
                        } else {
                            System.out.println("[wv] PASS js=" + value + " cookie=" + cookie
                                    + (changedConfiguration ? " changed-configuration" : ""));
                        }
                    });
                }
            });
            setContentView(view);
            if (System.getProperty("hello.wvinput") != null) { // a text field (tests/vm/webview-input.py): its value as typed, long press and keys
                view.setWebChromeClient(new android.webkit.WebChromeClient() {
                    @Override public boolean onConsoleMessage(android.webkit.ConsoleMessage m) { System.out.println("[wv] " + m.message()); return true; }
                });
                view.loadDataWithBaseURL(BASE, "<html><body style='margin:0'><input id=f value='" + (System.getProperty("hello.wvsymbols") != null ? "" : "word") + "' style='font-size:40px;width:100%;height:100vh'>"
                        + "<script>f.onkeydown = e => console.log('key=' + e.key + ' code=' + e.code); f.oninput = () => console.log('value=' + f.value); f.onfocus = () => console.log('focused'); document.onselectionchange = () => console.log('selection=' + f.selectionStart + ',' + f.selectionEnd)</script></body></html>",
                        "text/html", "utf-8", null);
                return;
            }
            if (System.getProperty("hello.wvgpu") != null) { // tests/vm/hub.py webgpu: does the page see WebGPU and get an adapter
                view.setWebChromeClient(new android.webkit.WebChromeClient() {
                    @Override public boolean onConsoleMessage(android.webkit.ConsoleMessage m) {
                        String t = m.message();
                        if (t.startsWith("gpu:")) System.out.println("[wg] " + (t.startsWith("gpu:ok") ? "PASS " : t.startsWith("gpu:info") ? "INFO " : "FAIL ") + t);
                        return true;
                    }
                });
                view.loadDataWithBaseURL(BASE, "<html><body><script>(async () => { try {"
                        + "if (!navigator.gpu) { console.log('gpu:none navigator.gpu is undefined (secure context: ' + isSecureContext + ')'); return; }"
                        + "let a = null, core = true, tried = ''; for (const o of [" + ("fallback".equals(System.getProperty("hello.wvgpu")) ? "{forceFallbackAdapter: true}, " : "") + "{}, {powerPreference: 'high-performance'}, {powerPreference: 'low-power'}, {featureLevel: 'compatibility'}, {forceFallbackAdapter: true}]) { try { a = await navigator.gpu.requestAdapter(o); } catch (e) { tried += ' ' + JSON.stringify(o) + '=' + e; } if (a) { core = o.featureLevel !== 'compatibility'; break; } tried += ' ' + JSON.stringify(o) + '=null'; } if (!a) { console.log('gpu:noadapter requestAdapter() gave null:' + tried); return; }"
                        + "console.log('gpu:info ' + [a.info.vendor, a.info.architecture, a.info.device, a.info.description, a.isFallbackAdapter].join('|')); const d = await a.requestDevice(); console.log('gpu:info device ok maxComputeInvocationsPerWorkgroup=' + d.limits.maxComputeInvocationsPerWorkgroup); d.addEventListener('uncapturederror', e => console.log('gpu:dawnerror ' + e.error.message)); d.lost.then(l => console.log('gpu:lost ' + l.reason + ' ' + l.message)); const n = 64, src = new Float32Array(n).map((_, k) => k + 1);"
                        + "const sh = d.createShaderModule({code: '@group(0) @binding(0) var<storage, read_write> v: array<f32>; @compute @workgroup_size(64) fn main(@builtin(global_invocation_id) g: vec3<u32>) { v[g.x] = v[g.x] * 2.0 + 1.0; }'});"
                        + "const buf = d.createBuffer({size: n * 4, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC | GPUBufferUsage.COPY_DST, mappedAtCreation: true});"
                        + "new Float32Array(buf.getMappedRange()).set(src); buf.unmap();"
                        + "const rb = d.createBuffer({size: n * 4, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});"
                        + "const pl = d.createComputePipeline({layout: 'auto', compute: {module: sh, entryPoint: 'main'}});"
                        + "const bg = d.createBindGroup({layout: pl.getBindGroupLayout(0), entries: [{binding: 0, resource: {buffer: buf}}]});"
                        + "const enc = d.createCommandEncoder(); const pass = enc.beginComputePass(); pass.setPipeline(pl); pass.setBindGroup(0, bg); pass.dispatchWorkgroups(1); pass.end();"
                        + "enc.copyBufferToBuffer(buf, 0, rb, 0, n * 4); d.queue.submit([enc.finish()]); await rb.mapAsync(GPUMapMode.READ);"
                        + "const out = new Float32Array(rb.getMappedRange()); let bad = 0; for (let k = 0; k < n; k++) if (out[k] !== src[k] * 2 + 1) bad++;"
                        + "if (bad) { console.log('gpu:computewrong ' + bad + ' of ' + n + ' wrong, first ' + out[0] + ' ' + out[1]); return; }"
                        + "const i = a.info || {}; console.log('gpu:ok ' + (core ? 'core' : 'compat') + ' compute=' + n + ' values correct (x*2+1, sum ' + out.reduce((x, y) => x + y) + ') vendor=' + i.vendor + ' arch=' + i.architecture + ' device=' + i.device + ' desc=' + i.description + ' features=' + [...a.features].length);"
                        + "} catch (e) { console.log('gpu:error ' + e); } })()</script></body></html>", "text/html", "utf-8", null);
                return;
            }
            view.loadDataWithBaseURL(BASE, "<html><body><h1>hello</h1></body></html>", "text/html", "utf-8", null);
        } catch (Throwable failure) { failure.printStackTrace(System.out); System.out.println("[wv] FAIL " + failure); }
    }
    // a long press's selection toolbar (Chromium's floating ActionMode)
    @Override public void onActionModeStarted(android.view.ActionMode mode) { System.out.println("[wv] action mode started"); }
    @Override public void onActionModeFinished(android.view.ActionMode mode) { System.out.println("[wv] action mode finished"); }
}

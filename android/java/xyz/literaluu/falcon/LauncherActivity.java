package xyz.literaluu.falcon;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.util.Base64;
import android.view.DragAndDropPermissions;
import android.view.DragEvent;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.CookieManager;
import android.webkit.JavascriptInterface;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

/** The launcher: its page in a web view, Microsoft's sign-in page in another, and the native side that does the work (native/launcher_jni.cpp). */
public final class LauncherActivity extends Activity {
    private static final int STORAGE = 1, CHOOSE = 2;
    private static final int MAX_MOD = 48 << 20;

    static {
        System.loadLibrary("falcon_launcher");
    }

    private native void nativeStart(byte[] home, byte[] roots, byte[] shared);
    private native byte[] nativeMessage(byte[] message);
    private native void nativeSignInDone(byte[] url, byte[] error);

    private FrameLayout root;
    private WebView page;
    private WebView signIn;
    private ValueCallback<Uri[]> chosen;
    private boolean asking;  // (the storage question is open: start when it is answered)
    private boolean starting;

    /** The folder in shared storage the game's files are in, or "" for the app's own: decided once, as the native side starts once. */
    static String shared;

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        root = new FrameLayout(this);
        root.setBackgroundColor(0xff0c0708);
        setContentView(root);
        if (shared == null && !storageAllowed() && !getPreferences(MODE_PRIVATE).getBoolean("askedStorage", false)) {
            askForStorage();
        } else {
            prepare();
        }
    }

    private boolean storageAllowed() {
        if (Build.VERSION.SDK_INT >= 30) return Environment.isExternalStorageManager();
        return checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    private void askForStorage() {
        asking = true;
        getPreferences(MODE_PRIVATE).edit().putBoolean("askedStorage", true).apply();
        new AlertDialog.Builder(this).setTitle("Falcon folder")
                .setMessage("Falcon can keep its mods, worlds and game files in a folder named Falcon in your storage, where you can add mods of your own. "
                        + "Android asks you to allow access to files for that. Your sign-in stays inside the app.")
                .setCancelable(false)
                .setPositiveButton("Allow", (dialog, which) -> requestStorage())
                .setNegativeButton("Keep inside the app", (dialog, which) -> {
                    asking = false;
                    prepare();
                })
                .show();
    }

    private void requestStorage() {
        if (Build.VERSION.SDK_INT < 30) {
            requestPermissions(new String[] {Manifest.permission.WRITE_EXTERNAL_STORAGE}, STORAGE);
            return;
        }
        try {
            startActivityForResult(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())), STORAGE);
        } catch (ActivityNotFoundException e) {
            asking = false;
            prepare();
        }
    }

    @Override
    public void onRequestPermissionsResult(int request, String[] permissions, int[] results) {
        if (request != STORAGE) return;
        asking = false;
        prepare();
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        if (request == STORAGE) {
            asking = false;
            prepare();
        } else if (request == CHOOSE && chosen != null) {
            Uri[] uris = null;
            if (result == RESULT_OK && data != null && data.getClipData() != null) {
                uris = new Uri[data.getClipData().getItemCount()];
                for (int i = 0; i < uris.length; ++i) uris[i] = data.getClipData().getItemAt(i).getUri();
            } else if (result == RESULT_OK && data != null && data.getData() != null) {
                uris = new Uri[] {data.getData()};
            }
            chosen.onReceiveValue(uris);
            chosen = null;
        }
    }

    // Moves the files into the shared folder the first time there is one (off the UI thread: game files are large), then starts.
    private void prepare() {
        if (asking || starting) return;
        starting = true;
        if (shared != null) {
            start();
            return;
        }
        if (!storageAllowed()) {
            shared = "";
            start();
            return;
        }
        TextView wait = new TextView(this);
        wait.setText("Moving Falcon's files to the Falcon folder...");
        wait.setTextColor(0xffffffff);
        wait.setGravity(android.view.Gravity.CENTER);
        root.addView(wait);
        new Thread(() -> {
            String folder = SharedFolder.prepare(getFilesDir(), new File(Environment.getExternalStorageDirectory(), "Falcon"));
            runOnUiThread(() -> {
                shared = folder;
                root.removeView(wait);
                if (!isDestroyed()) start();
            });
        }).start();
    }

    private void start() {
        try {
            nativeStart(utf8(getFilesDir().getAbsolutePath()), utf8(roots(this).getAbsolutePath()), utf8(shared));
            page = new WebView(this);
            page.setBackgroundColor(0xff0c0708);
            WebSettings settings = page.getSettings();
            settings.setJavaScriptEnabled(true);
            settings.setDomStorageEnabled(true);
            settings.setUseWideViewPort(true);
            settings.setLoadWithOverviewMode(true);
            page.setWebViewClient(new WebViewClient() {
                @Override
                public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                    return true;  // the page never leaves itself
                }
            });
            page.setWebChromeClient(new WebChromeClient() {
                @Override
                public boolean onShowFileChooser(WebView view, ValueCallback<Uri[]> callback, FileChooserParams params) {
                    if (chosen != null) chosen.onReceiveValue(null);
                    chosen = callback;
                    Intent pick = new Intent(Intent.ACTION_GET_CONTENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*").putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
                    try {
                        startActivityForResult(pick, CHOOSE);
                    } catch (ActivityNotFoundException e) {
                        chosen = null;
                        return false;
                    }
                    return true;
                }
            });
            // A file dragged in from a file manager beside the app (split screen): the page's own drop does not get those.
            page.setOnDragListener((view, event) -> {
                if (event.getAction() == DragEvent.ACTION_DROP) addDropped(event);
                return true;
            });
            page.addJavascriptInterface(new Object() {
                @JavascriptInterface
                public void post(String message) {
                    runOnUiThread(() -> answer(new String(nativeMessage(utf8(message)), StandardCharsets.UTF_8)));
                }
            }, "FalconHost");
            root.addView(page);
            page.loadDataWithBaseURL("https://falcon.invalid/", launcherPage(), "text/html", "utf-8", null);
        } catch (IOException e) {
            throw new IllegalStateException("the app's own files are missing", e);
        }
    }

    // The page was made for a desktop window: it is laid out 1000 units wide and scaled to the screen, and it finds the host under the names WebView2 gives it.
    private String launcherPage() throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (InputStream in = getAssets().open("launcher.html")) {
            copy(in, bytes);
        }
        String html = bytes.toString("UTF-8");
        String bridge = "<script>(function(){var l=[];window.chrome=window.chrome||{};window.chrome.webview={postMessage:function(m){FalconHost.post(m)},"
                + "addEventListener:function(t,f){l.push(f)}};window.falconReceive=function(m){l.forEach(function(f){f({data:m})})}})();</script>";
        html = html.replace("width=device-width, initial-scale=1.0", "width=1000");
        int head = html.indexOf("<head>");
        return head < 0 ? bridge + html : html.substring(0, head + 6) + bridge + html.substring(head + 6);
    }

    private void addDropped(DragEvent event) {
        DragAndDropPermissions permissions = requestDragAndDropPermissions(event);
        ClipData clip = event.getClipData();
        for (int i = 0; clip != null && i < clip.getItemCount(); ++i) {
            Uri uri = clip.getItemAt(i).getUri();
            if (uri == null) continue;
            try (InputStream in = getContentResolver().openInputStream(uri); Cursor row = getContentResolver().query(uri, null, null, null, null)) {
                String name = uri.getLastPathSegment();
                if (row != null && row.moveToFirst() && row.getColumnIndex(OpenableColumns.DISPLAY_NAME) >= 0) {
                    name = row.getString(row.getColumnIndex(OpenableColumns.DISPLAY_NAME));
                }
                ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                byte[] buffer = new byte[65536];
                for (int n = in.read(buffer); n > 0 && bytes.size() <= MAX_MOD; n = in.read(buffer)) bytes.write(buffer, 0, n);
                String message = new org.json.JSONObject().put("id", 0).put("method", "addMod")
                        .put("params", new org.json.JSONObject().put("name", name).put("data", Base64.encodeToString(bytes.toByteArray(), Base64.NO_WRAP))).toString();
                org.json.JSONObject reply = new org.json.JSONObject(new String(nativeMessage(utf8(message)), StandardCharsets.UTF_8));
                String said = reply.optBoolean("ok") ? "Added " + name + " to the mods folder." : name + ": " + reply.getJSONObject("error").optString("message");
                Toast.makeText(this, said, Toast.LENGTH_LONG).show();
            } catch (IOException | RuntimeException | org.json.JSONException e) {
                Toast.makeText(this, "That file could not be read.", Toast.LENGTH_LONG).show();
            }
        }
        if (permissions != null) permissions.release();
    }

    private void answer(String json) {
        if (page != null && !json.isEmpty()) {
            page.evaluateJavascript("window.falconReceive && window.falconReceive(" + org.json.JSONObject.quote(json) + ")", null);
        }
    }

    // ---- called by the native side, from any thread ----

    void emit(byte[] json) {
        String text = new String(json, StandardCharsets.UTF_8);
        runOnUiThread(() -> answer(text));
    }

    void quit(byte[] unused) {
        runOnUiThread(this::finish);
    }

    void openUrl(byte[] url) {
        String address = new String(url, StandardCharsets.UTF_8);
        runOnUiThread(() -> {
            try {
                startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(address)));
            } catch (ActivityNotFoundException e) {
                // no browser: nothing to open it in
            }
        });
    }

    void beginSignIn(byte[] data) {
        String[] parts = new String(data, StandardCharsets.UTF_8).split("\n", 2);
        runOnUiThread(() -> {
            closeSignIn();
            signIn = new WebView(this);
            signIn.getSettings().setJavaScriptEnabled(true);
            signIn.getSettings().setDomStorageEnabled(true);
            signIn.setWebViewClient(new WebViewClient() {
                private boolean finished(String url) {
                    if (!url.startsWith(parts[1])) return false;
                    closeSignIn();
                    nativeSignInDone(utf8(url), utf8(""));
                    return true;
                }

                @Override
                public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                    return finished(request.getUrl().toString());
                }

                @Override
                public void onPageStarted(WebView view, String url, android.graphics.Bitmap icon) {
                    if (finished(url)) view.stopLoading();
                }
            });
            root.addView(signIn, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
            signIn.requestFocus(View.FOCUS_DOWN);
            signIn.loadUrl(parts[0]);
        });
    }

    void endSignIn(byte[] unused) {
        runOnUiThread(this::closeSignIn);
    }

    void startGame(byte[] data) {
        String[] lines = new String(data, StandardCharsets.UTF_8).split("\n", -1);
        String[] arguments = new String[lines.length - 1];
        System.arraycopy(lines, 1, arguments, 0, arguments.length);
        CookieManager.getInstance().flush();
        runOnUiThread(() -> startActivity(new Intent(this, GameActivity.class).putExtra("token", lines[0]).putExtra("arguments", arguments).putExtra("shared", shared)));
    }

    private void closeSignIn() {
        if (signIn == null) return;
        root.removeView(signIn);
        signIn.destroy();
        signIn = null;
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        if (signIn != null && signIn.canGoBack()) {
            signIn.goBack();
        } else if (signIn != null) {
            closeSignIn();
            nativeSignInDone(utf8(""), utf8("cancelled"));
        } else {
            super.onBackPressed();
        }
    }

    static byte[] utf8(String text) {
        return text.getBytes(StandardCharsets.UTF_8);
    }

    /** The certificates the native side checks servers against, put where it can read them as a file. */
    static File roots(Activity activity) throws IOException {
        File file = new File(activity.getFilesDir(), "cacert.pem");
        try (InputStream in = activity.getAssets().open("cacert.pem"); OutputStream out = new FileOutputStream(file)) {
            copy(in, out);
        }
        return file;
    }

    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buffer = new byte[65536];
        for (int n = in.read(buffer); n > 0; n = in.read(buffer)) out.write(buffer, 0, n);
    }
}

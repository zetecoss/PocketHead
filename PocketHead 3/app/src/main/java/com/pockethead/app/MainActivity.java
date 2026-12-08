package com.pockethead.app;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.view.View;
import android.view.WindowManager;
import android.webkit.JavascriptInterface;
import android.webkit.WebView;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** The UI is a local web page; this class gives it devices, files and the audio engine. */
public class MainActivity extends Activity {
    private static final int PICK_FOLDER = 1;
    private static final int MIC_PERMISSION = 2;

    private WebView web;
    private SharedPreferences prefs;
    private AudioManager audio;
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private volatile boolean running;
    private boolean resumeAudio;
    private volatile String fileCache;

    private final AudioDeviceCallback deviceCallback = new AudioDeviceCallback() {
        @Override
        public void onAudioDevicesAdded(AudioDeviceInfo[] added) {
            js("window.onDevices&&onDevices()");
        }

        @Override
        public void onAudioDevicesRemoved(AudioDeviceInfo[] removed) {
            js("window.onDevices&&onDevices()");
        }
    };

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        prefs = getSharedPreferences("pockethead", MODE_PRIVATE);
        audio = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
        web = new WebView(this);
        web.getSettings().setJavaScriptEnabled(true);
        web.getSettings().setAllowFileAccess(true);
        web.getSettings().setTextZoom(100);
        web.addJavascriptInterface(new Bridge(), "Android");
        setContentView(web);
        web.loadUrl("file:///android_asset/index.html");
        audio.registerAudioDeviceCallback(deviceCallback, null);
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused) {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        // Android blocks the mic for background apps, so release the audio device.
        if (running) {
            resumeAudio = true;
            running = false;
            Engine.stop();
            js("window.onPaused&&onPaused()");
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        fileCache = null; // the user may have added files meanwhile
        if (resumeAudio) {
            resumeAudio = false;
            js("window.startAudio&&startAudio()");
        }
    }

    @Override
    protected void onDestroy() {
        audio.unregisterAudioDeviceCallback(deviceCallback);
        Engine.stop();
        worker.shutdown();
        web.destroy();
        super.onDestroy();
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        if (code == MIC_PERMISSION && results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED) {
            js("startAudio()");
        } else if (code == MIC_PERMISSION) {
            js("toast('Microphone permission is needed to hear your guitar')");
        }
    }

    @Override
    protected void onActivityResult(int code, int result, Intent data) {
        if (code != PICK_FOLDER || result != RESULT_OK || data == null || data.getData() == null) return;
        Uri tree = data.getData();
        getContentResolver().takePersistableUriPermission(tree,
                Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
        prefs.edit().putString("folder", tree.toString()).apply();
        fileCache = null;
        js("onFolder()");
    }

    private void js(String code) {
        if (web != null) web.post(() -> web.evaluateJavascript(code, null));
    }

    private static String typeName(int type) {
        switch (type) {
            case 1: return "Phone earpiece";
            case 2: return "Phone speaker";
            case 3: return "Wired headset";
            case 4: return "Headphones";
            case 5: return "Line in/out";
            case 8: return "Bluetooth (laggy)";
            case 11: return "USB audio";
            case 12: return "USB accessory";
            case 15: return "Phone mic";
            case 22: return "USB headset";
            default: return null;
        }
    }

    private JSONArray deviceList(int direction) throws JSONException {
        JSONArray list = new JSONArray();
        for (AudioDeviceInfo d : audio.getDevices(direction)) {
            String type = typeName(d.getType());
            if (type == null) continue;
            list.put(new JSONObject().put("id", d.getId()).put("name", type + " - " + d.getProductName()));
        }
        return list;
    }

    private boolean hasExternalInput() {
        for (AudioDeviceInfo d : audio.getDevices(AudioManager.GET_DEVICES_INPUTS)) {
            int t = d.getType();
            if (t == 3 || t == 5 || t == 11 || t == 12 || t == 22) return true;
        }
        return false;
    }

    private void scan(Uri tree, String docId, String prefix, int depth, JSONArray out) throws JSONException {
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, docId);
        String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE};
        try (Cursor c = getContentResolver().query(children, columns, null, null, null)) {
            while (c != null && c.moveToNext() && out.length() < 2000) {
                String id = c.getString(0);
                String name = c.getString(1);
                if (name == null) continue;
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    if (depth < 4 && !name.equals("riffs")) scan(tree, id, prefix + name + "/", depth + 1, out);
                    continue;
                }
                String lower = name.toLowerCase(Locale.ROOT);
                if (lower.endsWith(".nam") || lower.endsWith(".wav")) {
                    out.put(new JSONObject().put("name", name).put("path", prefix + name)
                            .put("uri", DocumentsContract.buildDocumentUriUsingTree(tree, id).toString()));
                }
            }
        }
    }

    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buffer = new byte[65536];
        long total = 0;
        int n;
        while ((n = in.read(buffer)) > 0) {
            total += n;
            if (total > 64L * 1024 * 1024) throw new IOException("file is too big");
            out.write(buffer, 0, n);
        }
    }

    private void loadFile(String kind, String uri) {
        boolean isModel = kind.equals("nam");
        String error = "";
        int rate = 0;
        boolean slim = false;
        File local = new File(getCacheDir(), isModel ? "current.nam" : "current.wav");
        try {
            try (InputStream in = getContentResolver().openInputStream(Uri.parse(uri));
                 OutputStream out = new FileOutputStream(local)) {
                if (in == null) throw new IOException("file not found");
                copy(in, out);
            }
            if (isModel) {
                String[] r = Engine.loadModel(local.getAbsolutePath()).split("\\|", 3);
                if (r[0].equals("ok")) {
                    rate = Integer.parseInt(r[1]);
                    slim = r[2].equals("1");
                } else {
                    error = r[1];
                }
            } else {
                error = Engine.loadIr(local.getAbsolutePath());
            }
        } catch (IOException | RuntimeException e) {
            error = String.valueOf(e.getMessage());
        }
        if (!error.isEmpty()) {
            // never keep playing the previous file under the new file's name
            if (isModel) Engine.clearModel();
            else Engine.clearIr();
        }
        js("onLoaded(" + JSONObject.quote(kind) + "," + JSONObject.quote(error) + "," + rate + "," + slim + ")");
    }

    /** Copies a finished recording into the "riffs" folder inside the model folder. */
    private void export(Uri tree, File source, String name) throws IOException, JSONException {
        String rootId = DocumentsContract.getTreeDocumentId(tree);
        Uri riffs = null;
        String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME};
        try (Cursor c = getContentResolver().query(
                DocumentsContract.buildChildDocumentsUriUsingTree(tree, rootId), columns, null, null, null)) {
            while (c != null && c.moveToNext()) {
                if ("riffs".equals(c.getString(1))) {
                    riffs = DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0));
                }
            }
        }
        if (riffs == null) {
            riffs = DocumentsContract.createDocument(getContentResolver(),
                    DocumentsContract.buildDocumentUriUsingTree(tree, rootId),
                    DocumentsContract.Document.MIME_TYPE_DIR, "riffs");
        }
        if (riffs == null) throw new IOException("can't create the riffs folder");
        Uri target = DocumentsContract.createDocument(getContentResolver(), riffs, "audio/x-wav", name);
        if (target == null) throw new IOException("can't create the file");
        try (InputStream in = new FileInputStream(source);
             OutputStream out = getContentResolver().openOutputStream(target)) {
            if (out == null) throw new IOException("can't write the file");
            copy(in, out);
        }
    }

    private void riff() {
        String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date());
        File wet = new File(getCacheDir(), "riff-" + stamp + ".wav");
        File dry = new File(getCacheDir(), "riff-" + stamp + "-DI.wav");
        String message;
        try {
            float seconds = Engine.saveRiff(wet.getAbsolutePath(), dry.getAbsolutePath());
            String folder = prefs.getString("folder", null);
            if (seconds <= 0) {
                message = "Nothing to save yet. Power on and play first.";
            } else if (folder != null) {
                export(Uri.parse(folder), wet, wet.getName());
                export(Uri.parse(folder), dry, dry.getName());
                message = "Saved last " + Math.round(seconds) + " s to the riffs folder (amp + clean DI)";
            } else {
                message = "Pick a model folder first, riffs are saved inside it";
            }
        } catch (Exception e) {
            message = "Couldn't save: " + e.getMessage();
        } finally {
            wet.delete();
            dry.delete();
        }
        js("onRiff(" + JSONObject.quote(message) + ")");
    }

    private class Bridge {
        @JavascriptInterface
        public String loadState() {
            return prefs.getString("state", "");
        }

        @JavascriptInterface
        public void saveState(String json) {
            prefs.edit().putString("state", json).apply();
        }

        @JavascriptInterface
        public String devices() {
            try {
                return new JSONObject().put("in", deviceList(AudioManager.GET_DEVICES_INPUTS))
                        .put("out", deviceList(AudioManager.GET_DEVICES_OUTPUTS))
                        .put("externalIn", hasExternalInput()).toString();
            } catch (JSONException e) {
                return "{\"in\":[],\"out\":[],\"externalIn\":false}";
            }
        }

        @JavascriptInterface
        public String start(int inputId, int outputId, int channel, int bursts) {
            if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
                runOnUiThread(() -> requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, MIC_PERMISSION));
                return "permission";
            }
            String error = Engine.start(inputId, outputId, channel, bursts);
            running = error.isEmpty();
            return error;
        }

        @JavascriptInterface
        public void stop() {
            running = false;
            Engine.stop();
        }

        @JavascriptInterface
        public void setParam(int id, float value) {
            Engine.set(id, value);
        }

        @JavascriptInterface
        public String status(boolean wantPitch) {
            return Engine.status(wantPitch);
        }

        @JavascriptInterface
        public void chooseFolder() {
            runOnUiThread(() -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK_FOLDER));
        }

        @JavascriptInterface
        public String files() {
            String cached = fileCache;
            if (cached != null) return cached;
            String folder = prefs.getString("folder", null);
            JSONArray out = new JSONArray();
            if (folder != null) {
                try {
                    Uri tree = Uri.parse(folder);
                    scan(tree, DocumentsContract.getTreeDocumentId(tree), "", 0, out);
                } catch (JSONException | RuntimeException e) {
                    return "[]"; // folder was deleted or permission revoked: the UI asks again
                }
            }
            fileCache = out.toString();
            return fileCache;
        }

        @JavascriptInterface
        public void load(String kind, String uri) {
            worker.execute(() -> loadFile(kind, uri));
        }

        @JavascriptInterface
        public void unload(String kind) {
            worker.execute(() -> {
                if (kind.equals("nam")) Engine.clearModel();
                else Engine.clearIr();
            });
        }

        @JavascriptInterface
        public void saveRiff() {
            worker.execute(MainActivity.this::riff);
        }
    }
}

package org.dev.runtime744;

import android.app.Activity;
import android.content.ClipData;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.webkit.MimeTypeMap;
import java.io.ByteArrayOutputStream;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Iterator;
import java.util.Locale;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.Callable;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import org.json.JSONArray;
import org.json.JSONObject;

final class DocumentFiles {
    private static final int LIMIT = 16777216;
    private static final int REQUEST = 747;
    private static Pick active;
    private static Activity heldOwner;
    private static Object heldSession;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final ThreadPoolExecutor IO = new ThreadPoolExecutor(2, 2, 30, TimeUnit.SECONDS, new ArrayBlockingQueue(16));
    private static final ArrayDeque<Pick> queue = new ArrayDeque<>();

    private static final class Pick {
        byte[] content;
        int operation;
        JSONObject options;
        Activity owner;
        ContentResolver resolver;
        long token;

        private Pick() {
        }
    }

    private DocumentFiles() {
    }

    static void resumed() {
        if (active == null && heldOwner == NativeUserInterface.currentActivity()) {
            try {
                cancelExit(heldSession);
            } catch (Exception e2) {
            }
            heldOwner = null;
            heldSession = null;
        }
        startNext();
    }

    private static byte[] bytes(int i3, byte[] bArr) {
        if (bArr.length > LIMIT) {
            return NativeUserInterface.response(2, "Document result exceeds 16 MiB");
        }
        byte[] bArr2 = new byte[bArr.length + 1];
        bArr2[0] = (byte) i3;
        System.arraycopy(bArr, 0, bArr2, 1, bArr.length);
        return bArr2;
    }

    private static void fail(long j2, Exception exc) {
        if (exc == null) {
            exc = new Exception("unknown");
        }
        String message = exc.getMessage();
        StringBuilder sb = new StringBuilder("Document operation failed: ");
        if (message == null) {
            message = exc.getClass().getSimpleName();
        }
        NativeUserInterface.documentResult(j2, NativeUserInterface.response(2, sb.append(message).toString()));
    }

    static byte[] command(final int operation, final byte[] content, final byte[] heading, final int flags, final long token) {
        if (content == null || heading == null || content.length > LIMIT || heading.length > 8192) {
            return NativeUserInterface.response(2, "Invalid document request");
        }
        return NativeUserInterface.onMain(new Callable<byte[]>() {
            @Override
            public byte[] call() throws Exception {
                Activity activityCurrentActivity = NativeUserInterface.currentActivity();
                if (activityCurrentActivity == null || activityCurrentActivity.isFinishing() || activityCurrentActivity.isDestroyed()) {
                    return NativeUserInterface.response(2, "Application has no foreground activity");
                }
                int i7 = operation;
                if (i7 < 14 || i7 > 26) {
                    return NativeUserInterface.response(2, "Unknown document operation");
                }
                if (!NativeUserInterface.documentRequest(token)) {
                    return NativeUserInterface.response(2, "Too many document requests");
                }
                try {
                    String str = new String(heading, StandardCharsets.UTF_8);
                    if (operation <= 17) {
                        Pick pick = new Pick();
                        pick.token = token;
                        pick.operation = operation;
                        pick.content = content;
                        pick.options = str.equals("[]") ? new JSONObject() : new JSONObject(str);
                        pick.resolver = activityCurrentActivity.getContentResolver();
                        pick.owner = activityCurrentActivity;
                        DocumentFiles.queue.add(pick);
                        DocumentFiles.startNextLater();
                    } else {
                        final ContentResolver resolver = activityCurrentActivity.getContentResolver();
                        final Uri uri = Uri.parse(str);
                        ThreadPoolExecutor threadPoolExecutor = DocumentFiles.IO;
                        threadPoolExecutor.execute(new Runnable() {
                            @Override
                            public void run() {
                                try {
                                    NativeUserInterface.documentResult(token, DocumentFiles.bytes(0, DocumentFiles.operate(resolver, operation, uri, content, flags)));
                                } catch (Exception e2) {
                                    DocumentFiles.fail(token, e2);
                                }
                            }
                        });
                    }
                } catch (Exception e2) {
                    DocumentFiles.fail(token, e2);
                }
                return NativeUserInterface.response(1, Long.toString(token));
            }
        });
    }

    private static Uri initial(String str) {
        if (str.startsWith("content://")) {
            return Uri.parse(str);
        }
        if (str.startsWith("/sdcard/")) {
            str = str.substring(8);
        } else if (str.startsWith("/storage/emulated/0/")) {
            str = str.substring(20);
        }
        if (str.startsWith("/") || str.contains("..")) {
            return null;
        }
        return DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:" + str);
    }

    private static void startNext() {
        Activity activityCurrentActivity;
        if (active != null) {
            return;
        }
        ArrayDeque<Pick> arrayDeque = queue;
        if (arrayDeque.isEmpty() || (activityCurrentActivity = NativeUserInterface.currentActivity()) == null || activityCurrentActivity.isFinishing() || activityCurrentActivity.isDestroyed()) {
            return;
        }
        Pick pickRemove = arrayDeque.remove();
        active = pickRemove;
        try {
            launch(pickRemove);
        } catch (Throwable e2) {
            active = null;
            if (heldOwner == pickRemove.owner) {
                heldOwner = null;
                heldSession = null;
            }
            fail(pickRemove.token,
                    e2 instanceof Exception ? (Exception) e2
                            : new Exception(e2));
            startNextLater();
        }
    }

    private static void startNextLater() {
        MAIN.post(new Runnable() {
            @Override
            public void run() {
                DocumentFiles.startNext();
            }
        });
    }

    private static void launch(Pick pick) throws Exception {
        String str;
        Uri uriInitial;
        heldOwner = pick.owner;
        heldSession = session();
        if (pick.operation == 16) {
            str = "android.intent.action.OPEN_DOCUMENT_TREE";
        } else {
            str = pick.operation == 17 ? "android.intent.action.CREATE_DOCUMENT" : "android.intent.action.OPEN_DOCUMENT";
        }
        Intent intent = new Intent(str);
        intent.addFlags(67);
        if (pick.operation != 16) {
            intent.addCategory("android.intent.category.OPENABLE");
            intent.setType("*/*");
            JSONArray jSONArrayOptJSONArray = pick.options.optJSONArray("extensionFilter");
            if (jSONArrayOptJSONArray != null && jSONArrayOptJSONArray.length() > 0) {
                if (jSONArrayOptJSONArray.length() > 64) {
                    throw new IllegalArgumentException("Too many file extensions");
                }
                int length = jSONArrayOptJSONArray.length();
                String[] strArr = new String[length];
                for (int i3 = 0; i3 < length; i3++) {
                    String mimeTypeFromExtension = MimeTypeMap.getSingleton().getMimeTypeFromExtension(jSONArrayOptJSONArray.getString(i3).replaceFirst("^\\.", "").toLowerCase(Locale.ROOT));
                    if (mimeTypeFromExtension == null) {
                        mimeTypeFromExtension = "*/*";
                    }
                    strArr[i3] = mimeTypeFromExtension;
                }
                if (length == 1) {
                    intent.setType(strArr[0]);
                } else {
                    intent.putExtra("android.intent.extra.MIME_TYPES", strArr);
                }
            }
        }
        if (pick.operation == 15) {
            intent.putExtra("android.intent.extra.ALLOW_MULTIPLE", true);
        }
        String strOptString = pick.options.optString("defaultPath", "");
        if (!strOptString.isEmpty() && (uriInitial = initial(strOptString)) != null) {
            intent.putExtra("android.provider.extra.INITIAL_URI", uriInitial);
        }
        String strOptString2 = pick.options.optString("title", "");
        if (!strOptString2.isEmpty()) {
            intent.putExtra("android.intent.extra.TITLE", strOptString2);
        }
        if (pick.operation == 17) {
            String strOptString3 = pick.options.optString("suggestedName", "untitled");
            String strReplaceFirst = pick.options.optString("defaultExtension", "").replaceFirst("^\\.", "");
            if (strOptString3.lastIndexOf(46) < 0 && !strReplaceFirst.isEmpty()) {
                strOptString3 = String.valueOf(strOptString3) + "." + strReplaceFirst;
            }
            intent.putExtra("android.intent.extra.TITLE", strOptString3);
        }
        pick.owner.startActivityForResult(intent, REQUEST);
    }

    static boolean activityResult(Activity activity, int i3, int i4, final Intent result) {
        try {
            Pick pick;
            if (i3 != REQUEST || (pick = active) == null) {
                return false;
            }
            if (pick.owner != activity && pick.owner != null
                    && !pick.owner.isFinishing()
                    && !pick.owner.isDestroyed()
                    && !pick.owner.isChangingConfigurations()) {
                return false;
            }
            pick.owner = activity;
            final Pick request = active;
            active = null;
            if (i4 != -1 || result == null) {
                NativeUserInterface.documentResult(request.token, NativeUserInterface.response(0, "null"));
            } else {
                try {
                    IO.execute(new Runnable() {
                        @Override
                        public void run() {
                            try {
                                DocumentFiles.selected(request, result);
                            } catch (Throwable th) {
                                try {
                                    DocumentFiles.fail(request.token, th instanceof Exception ? (Exception) th : new Exception(th));
                                } catch (Throwable th2) {
                                    android.util.Log.e("EclipseBootstrap",
                                            "document_result: fail() threw: " + th2);
                                }
                            }
                        }
                    });
                } catch (Throwable th) {
                    fail(request.token, th instanceof Exception ? (Exception) th : new Exception(th));
                }
            }
            try {
                resumed();
            } catch (Throwable th) {
                android.util.Log.e("EclipseBootstrap", "document_result: resumed failed: " + th);
            }
            try {
                startNextLater();
            } catch (Throwable th) {
                android.util.Log.e("EclipseBootstrap", "document_result: startNextLater failed: " + th);
            }
            return true;
        } catch (Throwable th) {
            android.util.Log.e("EclipseBootstrap", "document_result: failed, continuing: " + th);
            return false;
        }
    }

    private static Object session() throws Exception {
        Object objInvoke;
        Class<?> cls = Class.forName(Bootstrap.clientSetting("session_owner_class"));
        String strClientSetting = Bootstrap.clientSetting("session_owner_factory");
        try {
            objInvoke = cls.getMethod(strClientSetting, new Class[0]).invoke(null, new Object[0]);
        } catch (NoSuchMethodException e2) {
            objInvoke = cls.getField(strClientSetting).get(null);
        }
        Object objInvoke2 = objInvoke.getClass().getMethod(Bootstrap.clientSetting("session_controller_getter"), new Class[0]).invoke(objInvoke, new Object[0]);
        return objInvoke2.getClass().getField(Bootstrap.clientSetting("session_instance_field")).get(objInvoke2);
    }

    private static void cancelExit(Object obj) throws Exception {
        if (obj != null) {
            obj.getClass().getMethod(Bootstrap.clientSetting("session_cancel_exit"), new Class[0]).invoke(obj, new Object[0]);
        }
    }

    private static void restoreBackgroundExit(Pick pick) {
        if (NativeUserInterface.currentActivity() != null) {
            return;
        }
        try {
            Object objSession = session();
            if (objSession != null) {
                objSession.getClass().getMethod(Bootstrap.clientSetting("session_schedule_exit"), new Class[0]).invoke(objSession, new Object[0]);
            }
        } catch (Exception e2) {
        }
    }

    static void stopped(final Activity activity) {
        final Object ownerSession = heldOwner == activity ? heldSession : null;
        MAIN.post(new Runnable() {
            @Override
            public void run() {
                if (ownerSession == null) {
                    return;
                }
                if (DocumentFiles.heldSession == ownerSession || NativeUserInterface.currentActivity() == activity) {
                    try {
                        DocumentFiles.cancelExit(ownerSession);
                    } catch (Throwable e2) {
                        if (DocumentFiles.active != null && DocumentFiles.active.owner == activity) {
                            Pick pick = DocumentFiles.active;
                            DocumentFiles.active = null;
                            try {
                                activity.finishActivity(DocumentFiles.REQUEST);
                            } catch (Throwable ignored) {
                            }
                            DocumentFiles.fail(pick.token,
                                    e2 instanceof Exception ? (Exception) e2
                                            : new Exception(e2));
                            DocumentFiles.startNextLater();
                        }
                    }
                }
            }
        });
    }

    static void destroyed(Activity activity) {
        if (activity == null || activity.isChangingConfigurations()) {
            return;
        }
        if (heldOwner == activity) {
            heldOwner = null;
            heldSession = null;
        }
        Iterator<Pick> queued = queue.iterator();
        while (queued.hasNext()) {
            Pick pick = queued.next();
            if (pick.owner == activity) {
                queued.remove();
                fail(pick.token, new IllegalStateException(
                        "Document picker owner was destroyed"));
            }
        }
        Pick pick = active;
        if (pick == null || pick.owner != activity) {
            return;
        }
        active = null;
        fail(pick.token, new IllegalStateException("Document picker owner was destroyed"));
        startNextLater();
    }

    static void cancel(long j2) {
        Iterator<Pick> it = queue.iterator();
        while (it.hasNext()) {
            if (it.next().token == j2) {
                it.remove();
                return;
            }
        }
        Pick pick = active;
        if (pick != null && pick.token == j2) {
            active = null;
            try {
                if (pick.owner != null) {
                    pick.owner.finishActivity(REQUEST);
                }
            } catch (Throwable th) {
            }
            restoreBackgroundExit(pick);
            startNextLater();
        }
    }

    private static Uri document(Uri uri) {
        if (DocumentsContract.isTreeUri(uri) && !uri.getPathSegments().contains("document")) {
            return DocumentsContract.buildDocumentUriUsingTree(uri, DocumentsContract.getTreeDocumentId(uri));
        }
        return uri;
    }

    private static JSONObject describe(ContentResolver contentResolver, Uri uri) throws Exception {
        try (Cursor cursorQuery = contentResolver.query(document(uri), new String[]{"_display_name", "mime_type"}, null, null, null)) {
            if (cursorQuery != null && cursorQuery.moveToFirst()) {
                JSONObject jSONObject = new JSONObject();
                jSONObject.put("uri", uri.toString());
                String name = cursorQuery.getString(0);
                jSONObject.put("name", name == null ? "" : name);
                jSONObject.put("folder", "vnd.android.document/directory".equals(cursorQuery.getString(1)));
                return jSONObject;
            }
        }
        throw new FileNotFoundException("Selected document no longer exists");
    }

    private static void selected(Pick pick, Intent intent) throws Exception {
        JSONArray jSONArrayOptJSONArray;
        ArrayList arrayList = new ArrayList();
        ClipData clipData = intent.getClipData();
        if (clipData != null) {
            if (clipData.getItemCount() > 256) {
                throw new IllegalArgumentException("More than 256 files selected");
            }
            for (int i3 = 0; i3 < clipData.getItemCount(); i3++) {
                Uri itemUri = clipData.getItemAt(i3).getUri();
                if (itemUri != null) {
                    arrayList.add(itemUri);
                }
            }
        } else if (intent.getData() != null) {
            arrayList.add(intent.getData());
        }
        if (arrayList.isEmpty()) {
            throw new FileNotFoundException("Picker returned no documents");
        }
        if (pick.operation != 15 && arrayList.size() != 1) {
            throw new IllegalArgumentException("Expected one document");
        }
        JSONArray jSONArray = new JSONArray();
        Iterator it = arrayList.iterator();
        while (it.hasNext()) {
            Uri uri = (Uri) it.next();
            try {
                pick.resolver.takePersistableUriPermission(uri, intent.getFlags() & 3);
            } catch (SecurityException e2) {
            }
            JSONObject jSONObjectDescribe = describe(pick.resolver, uri);
            boolean z = jSONObjectDescribe.getBoolean("folder");
            if ((pick.operation == 16) != z) {
                throw new IllegalArgumentException("Unexpected document kind");
            }
            if (!z && (jSONArrayOptJSONArray = pick.options.optJSONArray("extensionFilter")) != null && jSONArrayOptJSONArray.length() > 0) {
                String lowerCase = jSONObjectDescribe.getString("name").toLowerCase(Locale.ROOT);
                boolean z2 = false;
                for (int i4 = 0; i4 < jSONArrayOptJSONArray.length(); i4++) {
                    String lowerCase2 = jSONArrayOptJSONArray.getString(i4).replaceFirst("^\\.", "").toLowerCase(Locale.ROOT);
                    z2 |= lowerCase2.equals("*") || lowerCase.endsWith(new StringBuilder(".").append(lowerCase2).toString());
                }
                if (!z2) {
                    throw new IllegalArgumentException("Selected file does not match extensionFilter");
                }
            }
            if (pick.operation == 17) {
                write(pick.resolver, uri, pick.content, false);
            }
            jSONArray.put(jSONObjectDescribe);
        }
        NativeUserInterface.documentResult(pick.token, bytes(0, (pick.operation == 15 ? jSONArray.toString() : jSONArray.getJSONObject(0).toString()).getBytes(StandardCharsets.UTF_8)));
    }

    private static void write(ContentResolver contentResolver, Uri uri, byte[] bArr, boolean z) throws Exception {
        try (OutputStream outputStreamOpenOutputStream = contentResolver.openOutputStream(document(uri), z ? "wa" : "wt")) {
            if (outputStreamOpenOutputStream == null) {
                throw new IOException("Document writer is unavailable");
            }
            outputStreamOpenOutputStream.write(bArr);
            outputStreamOpenOutputStream.flush();
        }
    }

    private static byte[] read(ContentResolver contentResolver, Uri uri) throws Exception {
        try (InputStream inputStreamOpenInputStream = contentResolver.openInputStream(document(uri))) {
            if (inputStreamOpenInputStream == null) {
                throw new IOException("Document reader is unavailable");
            }
            ByteArrayOutputStream byteArrayOutputStream = new ByteArrayOutputStream();
            byte[] bArr = new byte[8192];
            while (true) {
                int i4 = inputStreamOpenInputStream.read(bArr);
                if (i4 < 0) {
                    return byteArrayOutputStream.toByteArray();
                }
                if (i4 == 0) {
                    throw new IOException("Document reader made no progress");
                }
                if (i4 > LIMIT - byteArrayOutputStream.size()) {
                    throw new IOException("Document exceeds 16 MiB");
                }
                byteArrayOutputStream.write(bArr, 0, i4);
            }
        }
    }

    private static byte[] operate(ContentResolver contentResolver, int i3, Uri uri, byte[] bArr, int i4) throws Exception {
        if (!"content".equals(uri.getScheme())) {
            throw new IllegalArgumentException("A selected content URI is required");
        }
        if (i3 == 18) {
            return describe(contentResolver, uri).getString("name").getBytes(StandardCharsets.UTF_8);
        }
        if (i3 == 19 || i3 == 20) {
            try {
                boolean z = describe(contentResolver, uri).getBoolean("folder");
                boolean zMatches = i3 == 20 ? z : !z;
                return new byte[]{(byte) (zMatches ? 49 : 48)};
            } catch (FileNotFoundException e2) {
                return new byte[]{48};
            }
        }
        if (i3 == 21) {
            if (!DocumentsContract.deleteDocument(contentResolver, document(uri))) {
                throw new IOException("Document deletion failed");
            }
            return new byte[0];
        }
        if (i3 == 22) {
            return read(contentResolver, uri);
        }
        if (i3 == 23 || i3 == 24) {
            write(contentResolver, uri, bArr, i3 == 24);
            return new byte[0];
        }
        if (i3 == 26) {
            String str = new String(bArr, StandardCharsets.UTF_8);
            if (!str.isEmpty() && !str.equals(".") && !str.equals("..") && !str.contains("/") && !str.contains("\\") && str.indexOf(0) < 0) {
                Uri uriCreateDocument = DocumentsContract.createDocument(contentResolver, document(uri), "vnd.android.document/directory", str);
                if (uriCreateDocument == null) {
                    throw new IOException("Folder creation failed");
                }
                return describe(contentResolver, uriCreateDocument).toString().getBytes(StandardCharsets.UTF_8);
            }
            throw new IllegalArgumentException("Invalid folder name");
        }
        if (i3 != 25) {
            throw new IllegalArgumentException("Unknown document operation");
        }
        if (!describe(contentResolver, uri).getBoolean("folder")) {
            throw new IllegalArgumentException("Folder expected");
        }
        ArrayDeque arrayDeque = new ArrayDeque();
        HashSet hashSet = new HashSet();
        arrayDeque.add(uri);
        JSONArray jSONArray = new JSONArray();
        for (int i10 = 0; !arrayDeque.isEmpty() && i10 < 10000; i10++) {
            Uri uri2 = (Uri) arrayDeque.remove();
            String documentId = DocumentsContract.getDocumentId(document(uri2));
            if (hashSet.add(documentId)) {
                try (Cursor cursorQuery = contentResolver.query(DocumentsContract.buildChildDocumentsUriUsingTree(uri2, documentId), new String[]{"document_id"}, null, null, null)) {
                    if (cursorQuery == null) {
                        throw new IOException("Directory listing failed");
                    }
                    int i11 = 0;
                    while (cursorQuery.moveToNext()) {
                        if (i11 >= 10000 || jSONArray.length() >= 10000) {
                            throw new IOException("Directory entry limit");
                        }
                        String childId = cursorQuery.getString(0);
                        if (childId == null) {
                            i11++;
                            continue;
                        }
                        Uri uriBuildDocumentUriUsingTree = DocumentsContract.buildDocumentUriUsingTree(uri2, childId);
                        JSONObject jSONObjectDescribe = describe(contentResolver, uriBuildDocumentUriUsingTree);
                        jSONArray.put(jSONObjectDescribe);
                        if (i4 != 0 && jSONObjectDescribe.getBoolean("folder")) {
                            arrayDeque.add(uriBuildDocumentUriUsingTree);
                        }
                        i11++;
                    }
                }
            }
        }
        if (!arrayDeque.isEmpty()) {
            throw new IOException("Directory traversal limit");
        }
        return jSONArray.toString().getBytes(StandardCharsets.UTF_8);
    }
}
// kame_v1

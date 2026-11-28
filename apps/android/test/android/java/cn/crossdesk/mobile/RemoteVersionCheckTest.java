package cn.crossdesk.mobile;

import androidx.test.ext.junit.runners.AndroidJUnit4;
import org.json.JSONObject;
import org.junit.Test;
import org.junit.runner.RunWith;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;
import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class RemoteVersionCheckTest {
    private static byte[] json(String value) { return value.getBytes(StandardCharsets.UTF_8); }
    private static JSONObject host(Object version) {
        try { return new JSONObject().put("app_version", version); }
        catch (Exception error) { throw new AssertionError(error); }
    }
    private static final class Fetches implements RemoteVersionCheck.Fetcher {
        final List<Consumer<byte[]>> replies = new ArrayList<>();
        int cancellations;
        public RemoteVersionCheck.Cancellation fetch(Consumer<byte[]> reply) {
            replies.add(reply);
            return () -> cancellations++;
        }
    }

    static byte[] feed(String tag, String asset) {
        String root = "https://github.com/vshia98/crossdesk/releases/";
        return json("[{\"draft\":false,\"prerelease\":false,\"tag_name\":\"" + tag +
                "\",\"html_url\":\"" + root + "tag/" + tag + "\",\"assets\":[{\"name\":\"" + asset +
                "\",\"size\":100,\"state\":\"uploaded\",\"browser_download_url\":\"" + root +
                "download/" + tag + "/" + asset + "\"}]}]");
    }

    @Test public void sharedNativeComparisonMatchesIosReleaseOrdering() {
        String version = "v1.5.3-2-20260928";
        byte[] release = feed(version, "crossdesk-linux-arm64-" + version + ".deb");
        for (String installed : new String[]{"1.5.2", "v1.5.3-20260928", "1.5.3-1-20260929"})
            assertEquals("1.5.3-2", NativeSession.nCheckRelease(installed, release, "desktop")[0]);
        for (String installed : new String[]{"1.5.3-2-20260927", "1.5.3-3-20260928", "1.6.0"})
            assertEquals("", NativeSession.nCheckRelease(installed, release, "desktop")[0]);
    }

    @Test public void legacyVersionWaitsForConnectionAndNeverFetches() {
        for (Object version : new Object[]{null, JSONObject.NULL, 123, "", " ", "unknown", "ios-native", "1..5", "1.5-"}) {
            Fetches fetches = new Fetches(); int[] notices = {0};
            RemoteVersionCheck check = new RemoteVersionCheck(fetches, () -> notices[0]++);
            check.hostInfo(host(version)); assertEquals(0, notices[0]);
            check.connected(); assertEquals(1, notices[0]);
            check.hostInfo(host(version)); check.connected(); assertEquals(1, notices[0]);
            assertTrue(fetches.replies.isEmpty()); check.reset();
        }
    }

    @Test public void disconnectCancelsAndOldReplyCannotAffectANewPeer() {
        Fetches fetches = new Fetches(); int[] notices = {0};
        RemoteVersionCheck check = new RemoteVersionCheck(fetches, () -> notices[0]++);
        check.hostInfo(host("1.0.0")); check.connected(); check.reset();
        assertEquals(1, fetches.cancellations);
        fetches.replies.get(0).accept(feed("v2.0.0", "crossdesk-win-x64-v2.0.0.exe")); assertEquals(0, notices[0]);
        check.connected(); check.hostInfo(host("3.0.0"));
        fetches.replies.get(0).accept(feed("v2.0.0", "crossdesk-win-x64-v2.0.0.exe"));
        fetches.replies.get(1).accept(feed("v2.0.0", "crossdesk-win-x64-v2.0.0.exe")); assertEquals(0, notices[0]);
        check.reset(); assertEquals(1, fetches.cancellations);
    }

}

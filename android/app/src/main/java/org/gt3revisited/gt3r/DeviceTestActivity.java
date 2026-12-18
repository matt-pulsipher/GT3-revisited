package org.gt3revisited.gt3r;

/**
 * The device test (src/render/device_test.h): the game started again in a process of its own (android:process
 * ":devicetest"), with the test's arguments from GT3Activity.startDeviceTest. It measures, showing the scene it
 * measures, silent, writes its result file and ends; a driver that crashes or hangs there takes only this process down.
 */
public class DeviceTestActivity extends GT3Activity {
    public static final String EXTRA_ARGS = "org.gt3revisited.gt3r.DEVICE_TEST_ARGS";

    @Override
    protected String[] getArguments() {
        return arguments(getIntent());
    }

    /** The test's arguments in the intent that started it (none: an empty list). */
    public static String[] arguments(android.content.Intent intent) {
        String[] args = intent != null ? intent.getStringArrayExtra(EXTRA_ARGS) : null;
        return args != null ? args : new String[0];
    }
}

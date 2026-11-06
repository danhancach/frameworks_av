package com.android.server.audio;

// Host check. Khong nam trong src Soong cua services.
public final class SpeakerPortraitMonoPolicyCheck {
    public static void main(String[] args) {
        check(SpeakerPortraitMonoPolicy.degreesFromSurfaceRotation(0) == 0, "rot 0");
        check(SpeakerPortraitMonoPolicy.degreesFromSurfaceRotation(1) == 90, "rot 90");
        check(SpeakerPortraitMonoPolicy.degreesFromSurfaceRotation(2) == 180, "rot 180");
        check(SpeakerPortraitMonoPolicy.degreesFromSurfaceRotation(3) == 270, "rot 270");
        check(SpeakerPortraitMonoPolicy.degreesFromSurfaceRotation(9)
                == SpeakerPortraitMonoPolicy.ROTATION_UNKNOWN, "unknown surface");
        check(SpeakerPortraitMonoPolicy.isRequested(true, 0), "portrait pref");
        check(SpeakerPortraitMonoPolicy.isRequested(true, 180), "reverse portrait");
        check(!SpeakerPortraitMonoPolicy.isRequested(true, 90), "landscape same pref");
        check(!SpeakerPortraitMonoPolicy.isRequested(true, 270), "reverse landscape");
        check(!SpeakerPortraitMonoPolicy.isRequested(true, SpeakerPortraitMonoPolicy.ROTATION_UNKNOWN),
                "unknown does not keep portrait");
        check(!SpeakerPortraitMonoPolicy.isRequested(false, 0), "pref off");
        System.out.println("ok");
    }

    private static void check(boolean cond, String name) {
        if (!cond) {
            throw new AssertionError(name);
        }
    }
}

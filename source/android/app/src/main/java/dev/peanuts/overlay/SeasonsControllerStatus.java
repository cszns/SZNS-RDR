package dev.peanuts.overlay;

// Seasons: immutable controller status shared with the existing HUD refresh.
public final class SeasonsControllerStatus {
    public static final class State {
        public final int count, profile, motion;
        public State(int count, int profile, int motion) {
            this.count = count;
            this.profile = profile;
            this.motion = motion;
        }
        @Override public String toString() {
            return count + "/" + profile + "/" + motion;
        }
    }

    private static volatile State current = new State(0, 0, 0);

    public static State get() { return current; }

    public static void update(int count, int profile, int motion) {
        State old = current;
        if (old.count != count || old.profile != profile || old.motion != motion)
            current = new State(count, profile, motion);
    }
}

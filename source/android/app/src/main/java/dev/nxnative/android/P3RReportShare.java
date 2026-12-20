package dev.nxnative.android;

import android.content.Context;

import java.io.File;
import java.io.IOException;

/** P3R-Android: P3RReport.make for dev.peanuts.ui.StartCover (another package): the report zip of a run's log */
public final class P3RReportShare {
    private P3RReportShare() {}
    public static File make(Context c, File log, boolean running) throws IOException { return P3RReport.make(c, log, running); }
}

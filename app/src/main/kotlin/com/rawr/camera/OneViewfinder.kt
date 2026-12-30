package com.rawr.camera

import android.app.Activity
import android.app.ActivityManager
import java.lang.ref.WeakReference

/**
 * Rawr 17U fork: one viewfinder at a time. Android opens a second MainActivity over a running one when the app was first
 * opened in another way than by its icon (from an installer's "Open", a camera intent, a script). Each has its own native
 * engine, and only the first gets the stored shaders (VulkanDispatch pipelineCache: one device at a time): the second one
 * compiled them all again, with the viewfinder black for up to 19 s and every lens change several seconds late
 * (Paulo, Dec 29: three open). The new one closes itself and the running one comes to the front. Main thread only.
 */
object OneViewfinder {
    private val open = mutableListOf<WeakReference<Activity>>()

    /** From onCreate, before anything is built: true when another one runs ([activity] is then closing). */
    fun closeIfSecond(activity: Activity, restored: Boolean): Boolean {
        open.removeAll { it.get().let { a -> a == null || a === activity || a.isDestroyed } }
        val other = open.firstNotNullOfOrNull { r -> r.get()?.takeIf { !it.isFinishing && !it.isChangingConfigurations } }
        if (other == null || restored) {
            open += WeakReference(activity)
            return false
        }
        android.util.Log.i("RawrCamCapture", "SECOND_VIEWFINDER closed task=${activity.taskId} running=${other.taskId}")
        if (other.taskId != activity.taskId) runCatching {
            activity.getSystemService(ActivityManager::class.java)?.appTasks
                ?.firstOrNull { it.taskInfo?.taskId == other.taskId }
                ?.moveToFront()
        }
        activity.finish()
        return true
    }

    @androidx.annotation.VisibleForTesting
    internal fun clear() = open.clear()
}

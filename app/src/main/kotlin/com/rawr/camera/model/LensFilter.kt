package com.rawr.camera.model

/**
 * Rawr 17U fork (Paulo, Dec 28): which of a lens's variants its button on the lens bar holds. Each lens has its own, so
 * the 1x can be on 50MP Q with the tele on DCG; the two "ALL" ones are set on every lens at once, and one lens can then be
 * changed alone. Dual gain on every lens (DG ALL) is from Steve (his DG key, patch v70, Dec 27): DCG on the 1x and the
 * tele, DSG on the 0.6x, DAG on the front.
 */
enum class LensFilter(val label: String) {
    All("ALL"), FullRes("FULLRES"), FullResAll("FULLRES ALL"), Dg("DG"), DgAll("DG ALL");

    val fullRes: Boolean get() = this == FullRes || this == FullResAll
    val dualGain: Boolean get() = this == Dg || this == DgAll
    val everyLens: Boolean get() = this == FullResAll || this == DgAll

    /** What its last used variant is remembered under: once per kind, not per key of the row. */
    val memory: String get() = if (fullRes) "fullres" else if (dualGain) "dg" else ""

    fun holds(lens: LensCapability): Boolean = when {
        fullRes -> isFullRes(lens.id) || isFullRes(lens.displayName)
        dualGain -> isDualGain(lens.id) || isDualGain(lens.displayName)
        else -> true
    }

    companion object {
        /** The lens Photo or Video was on, brought back as the mode changed: nobody picked it, so it takes no filter off. */
        @Volatile var broughtBack: String? = null

        private val dualGainModes = setOf("DCG", "DSG", "DAG")
        private val fullResName = Regex("(^|\\s)\\d+(MP|>\\d+| SF)(\\s|$)", RegexOption.IGNORE_CASE)

        fun isDualGain(lensId: String): Boolean = lensId.trim().substringAfterLast(' ').uppercase() in dualGainModes

        /** "1x 50MP Q", "Tele 200>25", "Tele 200 SF". */
        fun isFullRes(lensId: String): Boolean = fullResName.containsMatchIn(lensId)

        fun isIsz(lensId: String): Boolean = lensId.split(' ').any { it.equals("ISZ", ignoreCase = true) }

        fun of(name: String?): LensFilter = entries.firstOrNull { it.name == name } ?: All

        /** The variants a lens's button holds: all of them when it has none of the filter's kind. */
        fun pool(members: List<LensCapability>, filter: LensFilter): List<LensCapability> =
            members.filter(filter::holds).ifEmpty { members }

        /** The lens a button (or the zoom dial) goes to: the one in use, else the variant it was left on in its [filter]. */
        fun shown(members: List<LensCapability>, selectedId: String, filter: LensFilter, remembered: String?): LensCapability {
            members.firstOrNull { it.id == selectedId }?.let { return it }
            val pool = pool(members, filter)
            return pool.firstOrNull { it.id == remembered }
                ?: (if (filter.fullRes) pool.firstOrNull { it.id.endsWith(" 50MP") } else null) ?: pool.first()
        }

        /**
         * Every lens's filter after a tap on [picked] with the lens [key] in use. [groups]: the lenses by their button. The lit key
         * goes back to ALL, over every lens if it is one of the "ALL" ones; a lens without the kind keeps what it had.
         */
        fun afterTap(
            now: Map<String, LensFilter>, groups: Map<String, List<LensCapability>>, key: String, picked: LensFilter
        ): Map<String, LensFilter> {
            fun has(group: String, f: LensFilter) = groups[group].orEmpty().any(f::holds)
            val lit = picked != All && picked == lit(now, groups, key)
            return when {
                lit && picked.everyLens -> now.filterValues { it != picked }
                lit || picked == All -> now - key
                picked.everyLens -> now + groups.keys.filter { has(it, picked) }.associateWith { picked }
                has(key, picked) -> now + (key to picked)
                else -> now
            }
        }

        /** The lens as it comes, none of the special modes: "1x Normal". Null: a button without one (an in-sensor zoom's own). */
        fun plain(members: List<LensCapability>): LensCapability? =
            members.firstOrNull { it.id.trim().substringAfterLast(' ').equals("Normal", ignoreCase = true) }

        /** The key lit in the row for the lens [key]. */
        fun lit(now: Map<String, LensFilter>, groups: Map<String, List<LensCapability>>, key: String): LensFilter {
            now[key]?.let { return it }
            // An in-sensor zoom, or the front without full resolution: lit while every lens that has the kind is on it.
            return listOf(FullResAll, DgAll).firstOrNull { f ->
                val able = groups.filterValues { it.any(f::holds) }.keys
                key !in able && able.isNotEmpty() && able.all { now[it] == f }
            } ?: All
        }
    }
}

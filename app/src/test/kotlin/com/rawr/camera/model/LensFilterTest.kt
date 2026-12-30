package com.rawr.camera.model

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** Rawr 17U fork: the variants each lens's button holds, lens by lens or on all of them. */
class LensFilterTest {
    private fun lens(id: String, group: String, own: Boolean = false) = LensCapability(id, id, group, "", group, own)
    private val main = listOf(lens("1x Normal", "main"), lens("1x DCG", "main"), lens("1x 50MP", "main"), lens("1x 50MP Q", "main"),
        lens("1x 50>25", "main"), lens("1x LOFIC", "main"))
    private val tele = listOf(lens("Tele Normal", "tele"), lens("Tele DCG", "tele"), lens("Tele 200>50", "tele"), lens("Tele 200 SF", "tele"),
        lens("Tele 50MP", "tele"))
    private val front = listOf(lens("Front Normal", "front"), lens("Front DAG", "front"))
    private val groups = (main + tele + front + lens("1x ISZ", "main", own = true)).groupBy { it.barGroup }

    @Test
    fun aFilterHoldsItsKind() {
        assertEquals(listOf("1x 50MP", "1x 50MP Q", "1x 50>25"), LensFilter.pool(main, LensFilter.FullRes).map { it.id })
        assertEquals(listOf("Tele 200>50", "Tele 200 SF", "Tele 50MP"), LensFilter.pool(tele, LensFilter.FullResAll).map { it.id })
        assertEquals(listOf("1x DCG"), LensFilter.pool(main, LensFilter.Dg).map { it.id })
        assertEquals(front, LensFilter.pool(front, LensFilter.FullRes))  // none: its button keeps them all
        assertTrue(LensFilter.isDualGain("0.6x DSG"))
        for (id in listOf("0.6 Normal", "1x LOFIC", "Tele ISZ Zoom", "Front Normal")) assertFalse(id, LensFilter.isFullRes(id))
    }

    @Test
    fun aButtonGoesToTheVariantLastUsedInItsFilter() {
        assertEquals("Tele 50MP", LensFilter.shown(tele, "1x DCG", LensFilter.FullRes, null).id)
        assertEquals("Tele 200 SF", LensFilter.shown(tele, "1x DCG", LensFilter.FullRes, "Tele 200 SF").id)
        assertEquals("Tele 50MP", LensFilter.shown(tele, "1x DCG", LensFilter.FullRes, "Tele DCG").id)
        // Dual gain on the lens in use alone does not move the others.
        assertEquals("Tele Normal", LensFilter.shown(tele, "1x DCG", LensFilter.All, null).id)
        assertEquals("Tele DCG", LensFilter.shown(tele, "1x DCG", LensFilter.DgAll, null).id)
        assertEquals("Tele Normal", LensFilter.shown(tele, "Tele Normal", LensFilter.DgAll, null).id)
    }

    @Test
    fun eachLensKeepsItsOwn() {
        val one = LensFilter.afterTap(emptyMap(), groups, "main", LensFilter.FullRes)
        assertEquals(mapOf("main" to LensFilter.FullRes), one)
        val two = LensFilter.afterTap(one, groups, "tele", LensFilter.Dg)
        assertEquals(mapOf("main" to LensFilter.FullRes, "tele" to LensFilter.Dg), two)
        assertEquals(mapOf("main" to LensFilter.FullRes), LensFilter.afterTap(two, groups, "tele", LensFilter.All))
        assertEquals(mapOf("main" to LensFilter.FullRes), LensFilter.afterTap(two, groups, "tele", LensFilter.Dg))
        assertEquals(two, LensFilter.afterTap(two, groups, "front", LensFilter.FullRes))  // the front has none
    }

    @Test
    fun theAllKeysSetEveryLensThatHasIt() {
        val all = LensFilter.afterTap(mapOf("tele" to LensFilter.FullRes), groups, "main", LensFilter.DgAll)
        assertEquals(setOf("main", "tele", "front"), all.keys)
        // One lens changed alone; the others stay.
        val mixed = LensFilter.afterTap(all, groups, "main", LensFilter.FullRes)
        assertEquals(LensFilter.FullRes, mixed["main"])
        assertEquals(LensFilter.DgAll, mixed["tele"])
        assertEquals(mapOf("main" to LensFilter.FullRes), LensFilter.afterTap(mixed, groups, "tele", LensFilter.DgAll))
        val full = LensFilter.afterTap(emptyMap(), groups, "front", LensFilter.FullResAll)
        assertEquals(setOf("main", "tele"), full.keys)
        // Seen from a lens without the kind it is lit, and a tap puts the others back.
        assertEquals(LensFilter.FullResAll, LensFilter.lit(full, groups, "front"))
        assertEquals(LensFilter.DgAll, LensFilter.lit(all, groups, "lens:1x ISZ"))
        assertEquals(emptyMap<String, LensFilter>(), LensFilter.afterTap(full, groups, "front", LensFilter.FullResAll))
        assertEquals(LensFilter.All, LensFilter.lit(mixed, groups, "lens:1x ISZ"))
    }

    @Test
    fun thePlainLensOfAButton() {
        assertEquals("1x Normal", LensFilter.plain(groups.getValue("main"))?.id)
        assertEquals("Tele Normal", LensFilter.plain(groups.getValue("tele"))?.id)
        assertEquals(null, LensFilter.plain(listOfNotNull(groups.values.flatten().firstOrNull { LensFilter.isIsz(it.id) })))
    }
}

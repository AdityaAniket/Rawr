package com.rawr.camera.ui

import com.rawr.camera.model.LensCapability
import org.junit.Assert.assertEquals
import org.junit.Test

class LensRowTest {
    private fun lens(name: String, group: String, own: Boolean = false) = LensCapability(name, name, "1", "", group, own)
    private val lenses = listOf(lens("0.6x Normal", "uw"), lens("1x Normal", "main"), lens("1x DCG", "main"),
        lens("1x ISZ", "main", own = true), lens("3.2x Normal", "tele"), lens("3.2x ISZ", "tele", own = true), lens("Front Normal", "front"))

    @Test
    fun onlyLensesWithTheirOwnButtonLeaveTheGroup() {
        val row = lensRow(lenses, flat = false)
        assertEquals(listOf("uw", "main", "lens:1x ISZ", "tele", "lens:3.2x ISZ", "front"), row.map { it.first })
        assertEquals(listOf("1x Normal", "1x DCG"), row[1].second.map { it.id })
        assertEquals(4, lensRow(lenses.map { it.copy(ownButton = false) }, flat = false).size)
        assertEquals(7, lensRow(lenses, flat = true).size)
    }

    @Test
    fun itStandsBesideItsGroupUnlessEditPlacedIt() {
        val order = listOf("tele", "main", "uw", "front", "lens:1x ISZ", "lens:3.2x ISZ")
        assertEquals(listOf("tele", "lens:3.2x ISZ", "main", "lens:1x ISZ", "uw", "front"), ownBesideItsGroup(order, lenses) { false })
        assertEquals(order, ownBesideItsGroup(order, lenses) { true })
    }

    @Test
    fun sevenLensesFitTheSeventeenUltra() {
        assertEquals(null, lensCellToFit(5, 396f, 1f))  // they fit as they are
        val six = lensCellToFit(6, 389f, 1f)!!
        val seven = lensCellToFit(7, 396f, 1f)!!
        assertEquals(389f, 6 * six + 5 * LENS_GAP_FITTED, .01f)
        assertEquals(396f, 7 * seven + 6 * LENS_GAP_FITTED, .01f)
        assertEquals(null, lensCellToFit(8, 396f, 1f))  // the bar moves with two fingers
        assertEquals(null, lensCellToFit(7, 356f, 1f))  // a narrow phone: too tight for the names
    }
}

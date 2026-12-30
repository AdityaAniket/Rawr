// Camera 0 on the 17 Ultra: seamless lens switching. From mikebilly's PR #21 (utalpt/rawr), changed by this fork.
// Members of NativeCameraController::Impl, included inside it: kept in a file of its own, so that Ed's changes to
// NativeCameraController.cpp and these do not meet. The controller only makes the calls listed near the end.
//
// The plain rear lenses (0.6x, 1x, tele) stream through the logical camera 0, one session with each lens's RAW as a
// physical output; a switch moves the request's RAW target (logicalSwitchLocked). No camera closes beside another, and
// the lenses not asked for stop their sensors (mikebilly's probe: 2.8 W with all three ready, 2.7 W for the 1x alone).
// From Steve (his patch v70, Dec 27): DCG, DSG and the in-sensor zoom lenses (1x ISZ, Tele ISZ) run inside it too, as other
// modes of the same sensors: a switch to one asks the sensor for its mode, where it closed and opened a camera. Each stays
// a lens of its own here, entered whenever it is picked (his patch made them a 2x zoom of the plain lens, not in the dark).
// Every other lens (50 MP, LOFIC, front) opens its own camera, as before.
// `adb shell setprop debug.rawr.logical_route 0` turns it off, as does Settings > Capture > Lens switch at Classic.
    bool logicalRouteFailed = false;  // camera 0 refused the layout once: direct routes for the rest of the run
    // Audit 11: a camera 0 start that configures but never delivers a frame (no start ladder on this route) falls back
    // to the direct routes, instead of a black viewfinder until the 8 s stall watchdog reopens camera 0 again.
    std::atomic<uint64_t> logicalWatchGeneration{0};
    int64_t logicalWatchUntilMs = 0;
    bool logicalSwitching = false;    // a camera 0 switch waits for the new lens's first frame (lock let go)
    std::map<std::string, int64_t> logicalLeftAtMs;  // when each camera 0 lens last stopped being the lens in use
    int64_t cameraZeroIdsRetryMs = 0;
    std::optional<std::vector<std::string>> cameraZeroIds;
    int logicalNoFrames = 0;  // audit 12: switches whose new lens never delivered (3 turn camera 0 off for the run)
    void noteLogicalNoFrameLocked() {
        if (++logicalNoFrames < 3 || logicalRouteFailed) return;
        logicalRouteFailed = true;
        diag("CAMERA_LOGICAL_FALLBACK lens=" + lensId + " reason=switch_no_frame count=" + std::to_string(logicalNoFrames));
    }
    uint64_t routeSeed = 0;     // audit 12: prepareControlForRouteLocked's last CAMERA_RAWR_AE_SEED (lock held)
    bool cutRequestLocked = false;  // audit 12: submitCutLocked's request: no AF/AE regions, no AF trigger
    bool grouped() const { return deviceSession.grouped(); }
    // Rawr 17U fork (Dec 23, lens11 phone test): on by default (16 photo and 40+ video switches, no crash, no fallback),
    // but only where it was tested: the 17U's built-in profile matched by its model number (audit 12: three vivo profiles passed
    // every other check). Not `verified`: the 2512BPNDAG under test is not on that list. `adb shell setprop debug.rawr.logical_route 1` forces it on anywhere, `0` off; the Lens
    // switch setting at Classic turns it off too (each switch there closed and reopened camera 0).
    bool logicalRouteWanted() const {
        const std::string v = systemProperty("debug.rawr.logical_route");
        if (v == "0") return false;
        if (v == "1") return true;
        // By the model alone: a lens profile of the user's own has the id "user", and logicalLensEligible checks each lens.
        return on17Ultra() && lensSwitchMode() != 0;
    }
    bool on17Ultra() const { return builtInMatch.rule == "model" && builtInMatch.profileId == "xiaomi_17_ultra"; }
    // Rawr 17U fork (Dec 23, audit 10): the camera 0 cut (`adb shell setprop debug.rawr.cut_gate`, read per switch).
    // 0: the swap as before (the new lens's first frames shot with the lens in use's exposure). 1: after the new lens's
    // first frame, one request with its controls (and its seeded Rawr AE) goes out beside the lens in use, and the swap
    // waits for the new lens's first result from it. 2, the default: that request moves the RAW target at once, no
    // pre-roll. Either way the lens in use stays on screen until then.
    // Lens11 phone test (4K60, 16 switches a mode): 0 and 1 lost 8-12 frames at every switch (holes of 117-200 ms,
    // 9% of the take); 2 lost at most one (1.4-2.5%), brightness settling within 1-6 frames.
    static int logicalCutMode() {
        const std::string v = systemProperty("debug.rawr.cut_gate");
        return v == "0" ? 0 : v == "1" ? 1 : 2;
    }
    struct LogicalCut {
        bool pending = false;
        const CameraDeviceSession* session = nullptr;
        uint64_t sessionGeneration = 0;
        uint64_t serial = 0;      // the first request carrying the incoming lens's controls
        uint64_t generation = 0;  // the incoming lens's
        bool seen = false;        // its first result from that request
        int64_t seenTimestampNs = 0;
        uint32_t hiddenOld = 0, earlyNew = 0;
        bool deferredSubmit = false;
        uint64_t reader = 0;      // in-sensor zoom: the reader that changes lens with this cut (0: none does)
        bool readerTold = false;
    } logicalCut;
    // Only while the session that sent the cut is the one streaming (a restart beside the wait starts clean).
    bool logicalCutActiveLocked() const {
        return logicalCut.pending && active && &deviceSession == logicalCut.session &&
               deviceSession.sessionGeneration() == logicalCut.sessionGeneration;
    }
    // The incoming lens's controls worked out on the live state and put back.
    struct IncomingControls {
        CameraControlState control;
        bool halShutter = false, halIso = false;
        uint64_t seed = 0;  // rawrAePending's packing; 0 = none
    };
    // CAMERA_LOGICAL_SEED_RESIDUAL: how far Rawr AE moved from the cut's seed 0.5 s on (a per-lens bias to learn).
    int64_t cutSeedAtMs = -1;
    uint64_t cutSeed = 0;
    std::string cutSeedFrom, cutSeedTo;
    const std::vector<std::string>& cameraZeroPhysicalIds() {
        if (cameraZeroIds && (!cameraZeroIds->empty() || monotonicMs() < cameraZeroIdsRetryMs)) return *cameraZeroIds;
        cameraZeroIds.emplace();
        cameraZeroIdsRetryMs = monotonicMs() + 5000;  // a failed query (provider restarting) is tried again later
        ACameraManager* manager = ACameraManager_create();
        ACameraMetadata* chars = nullptr;
        if (manager && ACameraManager_getCameraCharacteristics(manager, "0", &chars) == ACAMERA_OK && chars) {
            // Audit 12: answered: no physical ids means camera 0 is one sensor, not "ask again in 5 s".
            cameraZeroIdsRetryMs = std::numeric_limits<int64_t>::max();
            ACameraMetadata_const_entry e{};
            if (ACameraMetadata_getConstEntry(chars, ACAMERA_LOGICAL_MULTI_CAMERA_PHYSICAL_IDS, &e) == ACAMERA_OK &&
                e.data.u8) {
                std::string id;
                for (uint32_t i = 0; i < e.count; ++i) {
                    if (e.data.u8[i] == 0) {
                        if (!id.empty()) cameraZeroIds->push_back(id);
                        id.clear();
                    } else {
                        id += char(e.data.u8[i]);
                    }
                }
                if (!id.empty()) cameraZeroIds->push_back(id);
            }
            ACameraMetadata_free(chars);
        }
        if (manager) ACameraManager_delete(manager);
        std::string ids;
        for (const auto& id : *cameraZeroIds) ids += (ids.empty() ? "" : ",") + id;
        diag("CAMERA_LOGICAL_GROUP physicalIds=" + (ids.empty() ? std::string("none") : ids));
        return *cameraZeroIds;
    }
    // A lens camera 0 can carry: a plain route on one of its physical cameras, RAW16, request-scope keys only (the
    // session is shared, so a lens's session keys would hold for every lens).
    bool sensorModesAllowed() const { return !cadencePolicy.videoMode() || cadencePolicy.videoFps() <= 30; }
    bool logicalLensEligible(const LensRoute& r) {
        if (!plainRoute(r) || r.lensId.rfind("Front", 0) == 0 || r.companionSize ||
            r.preferredStream.format != geometry::RawPixelFormat::Raw16 || r.cameraId.empty() || r.cameraId == "0")
            return false;
        // Review 10: only keys proven on camera 0: the tele's optics position, and since Dec 27 the sensor mode. (5285b441
        // saw every capture fail with that key: with two lenses asked for at once. ISZ probe 2: one at a time, all work.)
        // Dec 27: DCG and DSG too, so that they switch among each other (and from and to the plain lenses) as those do. At
        // 60 fps the sensor has modes of its own: there they run on their own cameras (logicalGroupFor, switchInCameraZeroLocked).
        const bool mode = namesSensorMode(r);
        if (mode && (!on17Ultra() || r.sensorLayoutBlock != 1 || normalSensorMode(r.cameraId) < 0))
            return false;
        for (const auto& k : r.vendorKeys)
            if (k.enabled && !(mode && k.tag == kSensorModeTag) && (k.scope != CameraKeySetting::Scope::Request || k.tag.rfind("xiaomi.zoomRatio.debug.", 0) != 0))
                return false;
        const auto& ids = cameraZeroPhysicalIds();
        return std::find(ids.begin(), ids.end(), r.cameraId) != ids.end();
    }
    // The route as camera 0 streams it: the logical camera, the lens's own camera as the physical output.
    static LensRoute logicalRouteFor(LensRoute r) {
        r.physicalCameraId = r.cameraId;
        r.cameraId = "0";
        r.disableCompanion = true;
        r.logicalGroup = true;
        return r;
    }
    // Every other lens camera 0 can carry beside `main`: one per physical camera, the profile's first eligible lens.
    std::vector<LensRoute> logicalGroupFor(const LensRoute& main) {
        std::vector<LensRoute> group;
        // Layouts camera 0 isn't given: RAW video's monitor surface, a forced companion (review 10: they latched the
        // fallback for the whole run).
        if (!logicalRouteWanted() || logicalRouteFailed || rawrcam::video::pip::enabled() || !preferredCameraId.empty() ||
            deviceSession.monitorWindow() || systemProperty("debug.rawr.companion_stream") == "1" ||
            !logicalLensEligible(main) || (namesSensorMode(main) && !sensorModesAllowed()))
            return group;
        std::set<std::string> cameras{main.cameraId};
        // Of the same kind first (plain with plain, DCG with DSG), else whatever the camera has.
        for (const bool sameKind : {true, false})
            for (const auto& lens : profile.lenses) {
                if (group.size() >= 2) break;  // SessionEngine's three reader slots: the lens in use and two more
                if (cameras.count(lens.cameraId) || (namesSensorMode(lens) == namesSensorMode(main)) != sameKind ||
                    !logicalLensEligible(lens))
                    continue;
                cameras.insert(lens.cameraId);
                group.push_back(logicalRouteFor(lens));
            }
        return group;
    }
    // The other lenses of the group's cameras: the sensor's other modes, and the in-sensor zoom of the plain ones. They take
    // turns in the same readers.
    std::vector<LensRoute> logicalModesFor(const LensRoute& main, const std::vector<LensRoute>& group) {
        std::vector<LensRoute> modes;
        if (group.empty() || !on17Ultra() || !callbacks.readerCarries) return modes;
        std::set<std::string> cameras{main.cameraId}, taken{main.lensId};
        for (const auto& g : group) {
            cameras.insert(g.physicalCameraId);
            taken.insert(g.lensId);
        }
        for (const auto& lens : profile.lenses) {
            if (!cameras.count(lens.cameraId)) continue;
            if (logicalLensEligible(lens)) {
                if (taken.insert(lens.lensId).second) modes.push_back(logicalRouteFor(lens));
                continue;
            }
            if (!sharedInSensorZoom(lens)) continue;
            // It runs in the reader its camera already has: that lens's stream.
            for (const auto& own : profile.lenses)
                if (own.cameraId == lens.cameraId && (own.lensId == main.lensId || taken.count(own.lensId)) && logicalLensEligible(own)) {
                    LensRoute zoomed = lens;
                    zoomed.preferredStream = own.preferredStream;
                    if (taken.insert(lens.lensId).second) modes.push_back(logicalRouteFor(std::move(zoomed)));
                    break;
                }
        }
        return modes;
    }

    // The plain lenses: nothing in their route needs a camera of its own.
    static bool plainRoute(const LensRoute& r) {
        return r.physicalCameraId.empty() && !r.photoStream && !r.separatePhotoSession && r.vendorGate.empty() &&
               !r.lofic && !r.auxJpegSize && !r.rawBufferUsage && r.rawBufferCount == 0 && !r.highResLive &&
               effectiveCameraApi(r) != CameraApi::Java;
    }
    // A capture or its preparation under way: no lens restarts for power (CAMERA_PARKED_IDLE / _SWAP).
    // stillLeases: the still leases too (ZSL / merge bursts collecting off the repeating stream). A switch the user
    // asked for ignores them (it would fall to the classic switch, which closes everything: review 2).
    bool captureBusyLocked(bool stillLeases = true) {
        return (stillLeases && stillCapturesInFlight().load(std::memory_order_relaxed) != 0) ||
               fullSizeSequence.busy() || control.flashSequence || flashFrameTag.load(std::memory_order_relaxed) != 0 ||
               longExposureTag.load(std::memory_order_relaxed) != 0 || photoSessionBusyLocked() || deviceSession.photoSessionOpen() ||
               deviceSession.viewfinderSessionDown() || deviceSession.monitorConfigured() || fullSizeRestorePending ||
               fullSizeRestoreInProgress || retainFullSizeFocus || preparingFocus;
    }
    uint32_t zoomHoldTap = 0;  // setLens's tap, for the swap's release (DigitalZoom.h)
    std::optional<LensRoute> activeRoute;  // deviceSession's selected route
    bool switchBlocksCaptures = false;     // from the switch's first request to its swap: no capture starts
    bool captureBlockedLocked() const { return switchBlocksCaptures || logicalCutActiveLocked(); }
    // The lens in use's device failed or was disconnected: a switch waiting on it gives up.
    uint64_t deadDeviceGeneration = 0;
    std::optional<std::array<int32_t, 2>> currentFpsRangeLocked() const {
        return cameraTargetFpsRange(control, false);
    }
    static int64_t manualFrameMsFor(const CameraControlState& c) {
        // M and S set the shutter; I's stored one is left over from them (the AE picks it there).
        if (c.exposureMode == ExposureControlMode::Auto || c.exposureMode == ExposureControlMode::IsoPriority ||
            c.requestedExposureTimeNs <= 0)
            return 0;
        return std::min(c.requestedExposureTimeNs, kViewfinderShutterMaxNs) / 1'000'000;
    }
    // RAW frames that may still land after a lens is no longer asked for (the pipeline depth; 8 is the usual maximum).
    static constexpr uint64_t kTrailingRawFrames = 8;
    // Rawr 17U fork (Dec 23, audit 10): the incoming lens's controls (prepareControlForRouteLocked on the live state,
    // all put back), with the seeded Rawr AE pair on them when Rawr AE can take it.
    IncomingControls incomingControlsLocked(const CameraDeviceSession::GroupLens& g, CameraDeviceSession& session) {
        const CameraControlState savedControl = control;
        const bool savedShutter = halShutterPriority, savedIso = halIsoPriority;
        const auto savedCadence = cadencePolicy;
        const uint64_t livePending = rawrAePending.load(std::memory_order_relaxed);
        const auto savedOis = rawrcam::geometry::stabilizerOisReported().load(std::memory_order_relaxed);
        rawrAePending.store(0, std::memory_order_relaxed);
        const CameraControlState initial = g.control;
        routeSeed = 0;
        prepareControlForRouteLocked(g.route, session, &initial);  // seeds rawrAePending (CAMERA_RAWR_AE_SEED)
        // The session's context is still the lens in use's here; the incoming lens's manual WB uses its own white.
        if (g.context) control.capabilities.wbDisplayCalibration = g.context->color;
        IncomingControls in;
        // Audit 12: the seed as prepare computed it (routeSeed, under this lock), not read back from rawrAePending,
        // which the frame lane writes without the lock (an AE step of the lens in use landed in between: ~1 EV off).
        in.seed = routeSeed;
        // The same sensor in another mode (1x Normal, 1x DCG): no seed was worked out, the exposure goes on.
        if (!in.seed && sameReaderSwitch && savedControl.rawrAeActive && savedControl.rawrAeExposureTimeNs > 0 &&
            savedControl.rawrAeSensitivity > 0)
            in.seed = uint64_t(savedControl.rawrAeExposureTimeNs) << 24 | uint64_t(savedControl.rawrAeSensitivity);
        if (control.exposureMode == ExposureControlMode::Auto) in.seed = seedWithin(g.route, in.seed);
        if (in.seed && control.exposureMode != ExposureControlMode::Manual && rawrAeEligibleLocked()) {
            control.rawrAeActive = true;
            control.rawrAeExposureTimeNs = static_cast<int64_t>(in.seed >> 24);
            control.rawrAeSensitivity = static_cast<int32_t>(in.seed & 0xFFFFFFu);
        } else {
            in.seed = 0;
        }
        in.control = control;
        in.halShutter = halShutterPriority;
        in.halIso = halIsoPriority;
        control = savedControl;
        halShutterPriority = savedShutter;
        halIsoPriority = savedIso;
        cadencePolicy = savedCadence;
        rawrAePending.store(livePending, std::memory_order_relaxed);
        rawrcam::geometry::stabilizerOisReported().store(savedOis, std::memory_order_relaxed);
        publishProfileLocked();  // the lens in use's again (prepareControlForRouteLocked published the incoming's)
        return in;
    }
    // An exposure for a sensor mode that stops at a lower ISO: the shutter takes the rest.
    static uint64_t seedWithin(const LensRoute& to, uint64_t seed) {
        const int64_t shutter = int64_t(seed >> 24), iso = int64_t(seed & 0xFFFFFFu), top = sensorModeIsoMax(to);
        if (seed == 0 || top <= 0 || iso <= top) return seed;
        const int64_t longer = std::min<int64_t>(std::max<int64_t>(shutter, kViewfinderShutterMaxNs),
                                                 int64_t(double(shutter) * double(iso) / double(top)));
        return uint64_t(longer) << 24 | uint64_t(top);
    }
    // The repeating request once with the incoming lens's controls; control stays the lens in use's (its in-flight
    // results are still processed against it). Starts the cut: the serial the swap waits for.
    bool submitCutLocked(const IncomingControls& in, const CameraDeviceSession* session, uint64_t generation,
                         uint64_t reader = 0) {
        const CameraControlState kept = control;
        const bool keptShutter = halShutterPriority, keptIso = halIsoPriority;
        control = in.control;
        halShutterPriority = in.halShutter;
        halIsoPriority = in.halIso;
        logicalCut = {};
        // Audit 12: the lens in use's tap regions are its own frame's coordinates, and a pending AF trigger would be
        // spent on the new lens's first frames: the cut goes without both (the swap's submit sends the new lens's).
        cutRequestLocked = true;
        const bool sent = submitRepeatingLocked();
        cutRequestLocked = false;
        const uint64_t serial = requests.latestSubmittedSerial();
        control = kept;
        halShutterPriority = keptShutter;
        halIsoPriority = keptIso;
        if (!sent) return false;
        logicalCut.pending = true;
        logicalCut.session = session;
        logicalCut.sessionGeneration = session->sessionGeneration();
        logicalCut.serial = serial;
        logicalCut.generation = generation;
        logicalCut.reader = reader;
        return true;
    }
    // Lock let go: the incoming lens's first result from the cut request, and a RAW of it held. Capped at the trailing
    // frames' bound plus 4 frames (250 ms at 60 fps, 450 ms at 30 fps).
    template <typename Current>
    bool waitLogicalCutLocked(std::unique_lock<std::mutex>& lock, uint64_t generation, uint64_t heldAtCut,
                              int64_t frameMs, const Current& stillCurrent) {
        const auto ready = [&] { return logicalCut.seen && callbacks.heldRawFrames(generation) > heldAtCut; };
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(std::clamp<int64_t>(
                                  int64_t(kTrailingRawFrames + 4) * frameMs + 50, 300, 1500));
        while (stillCurrent() && !ready() && std::chrono::steady_clock::now() < deadline)
            captureChanged.wait_for(lock, std::chrono::milliseconds(4));  // results wake it; frames are polled
        return ready();
    }
    // Camera 0 switch: the new lens's RAW joins the request beside the lens in use's, the swap waits for its first
    // frame (the lens in use on screen and recording meanwhile), then the viewfinder takes its reader and the request
    // goes out with its controls and its RAW alone. One session throughout: nothing opens or closes.
    // Audit 10 (debug.rawr.cut_gate, logicalCutMode): 1 adds the cut after that first frame, 2 replaces both with it.
    bool logicalSwitchLocked(std::unique_lock<std::mutex>& lock, const std::string& value) {
        const auto diagFn = [this](const std::string& line) { diag(line); };
        const auto skip = [&](const char* reason) {
            diag("CAMERA_LOGICAL_SWITCH_SKIP from=" + lensId + " to=" + value + " reason=" + reason);
            return false;
        };
        if (!deviceSession.groupLens(value)) return skip("not_in_group");
        if (lensSwitchMode() == 0) return skip("off");  // Classic: the usual switch, camera 0 too
        if (!callbacks.configurePreview || !callbacks.promoteStandbyRawWindow || !callbacks.heldRawFrames)
            return skip("callbacks");
        if (!active || starting || shutDown || !deviceSession.hasSession() || !deviceSession.hasDevice() ||
            !activeRoute)
            return skip("state");
        if (fullSizeSequence.busy() || photoSessionBusyLocked() || deviceSession.photoSessionOpen() ||
            deviceSession.viewfinderSessionDown() || fullSizeRestorePending || fullSizeRestoreInProgress ||
            retainFullSizeFocus || preparingFocus || captureBusyLocked(/*stillLeases=*/false))
            return skip("busy");
        const int64_t t0 = monotonicMs();
        const std::string fromLens = lensId;
        CameraDeviceSession* const session = &deviceSession;
        const uint64_t sessionGeneration = session->sessionGeneration();
        // The lens in use's frame time (its range's slowest, or a manual shutter's): its request paces both lenses.
        int64_t frameMs = manualFrameMsFor(control);
        if (const auto range = currentFpsRangeLocked(); range && (*range)[0] > 0)
            frameMs = std::max<int64_t>(frameMs, 1000 / (*range)[0]);
        frameMs = std::max<int64_t>(frameMs, 1000 / std::max(1, cadencePolicy.videoMode() ? cadencePolicy.videoFps() : 30));
        const auto stillCurrent = [&] {
            return active && !shutDown && lensId == fromLens && &deviceSession == session &&
                   deadDeviceGeneration != session->generation() &&
                   session->sessionGeneration() == sessionGeneration;
        };
        logicalSwitching = true;
        switchBlocksCaptures = true;  // no capture starts on the lens in use until the swap is sent (reviews 10)
        struct Done {
            Impl* self;
            ~Done() {
                self->logicalSwitching = false;
                self->switchBlocksCaptures = false;
                self->sameReaderSwitch = false;
                self->handoverStepEv.reset();
                self->logicalCut.pending = false;  // audit 10: every way out ends the cut
                self->captureChanged.notify_all();
            }
        } done{this};
        // Just left (A -> B -> A): its own frames still in flight would count as its RAW back. They stop within the
        // camera's pipeline depth; wait that out first, the lens in use on screen meanwhile.
        if (const auto left = logicalLeftAtMs.find(value); left != logicalLeftAtMs.end()) {
            const int64_t until = left->second + 8 * frameMs + 50;
            while (stillCurrent() && monotonicMs() < until)
                captureChanged.wait_for(lock, std::chrono::milliseconds(4));
        }
        if (!stillCurrent()) return false;  // the usual switch decides (a stop or restart took the session)
        const CameraDeviceSession::GroupLens* g = session->groupLens(value);
        if (!g) return skip("not_in_group");
        const uint64_t generation = g->generation;
        const LensRoute route = g->route;
        const CameraControlState incomingControl = g->control;
        const uint64_t heldBefore = callbacks.heldRawFrames(generation);
        // Sensor modes: the lenses of one sensor take turns in its reader; the cut's first frame hands it over.
        const uint64_t reader = g->readerBase;
        const bool handsOver = reader != 0 && readerLens[reader].latest(reader) != generation;
        sameReaderSwitch = g->window == session->rawWindow();
        if ((handsOver || sameReaderSwitch) && !callbacks.readerCarries) return skip("callbacks");
        // From Steve's patch v71 (camera/LensHandover.h): the zoom passing over to a lens that shows the same view hands it
        // the brightness and the focus. A lens's button to another view does not: that lens meters its own.
        const bool viewStays = on17Ultra() && sameView(handoverView(*activeRoute), handoverView(route));
        const bool viewGoesOn = viewStays && !sameReaderSwitch;
        handoverStepEv = viewGoesOn ? sensitivityStepEv(activeRoute->physicalCameraId, fromLens, route.physicalCameraId, value)
                                    : std::nullopt;
        // The brightness into and out of an in-sensor zoom too (Dec 28): it came on 0.3 to 0.5 EV darker, metered by itself.
        // By its button it shows another part of the scene: then the exposure goes on, and eases to its own from there.
        const bool fromIsz = activeRoute->sensorLayoutBlock == 2, toIsz = route.sensorLayoutBlock == 2;
        const auto modeStep = !viewStays && on17Ultra() && activeRoute->physicalCameraId == route.physicalCameraId
                                  ? modeStepEv(route.physicalCameraId, fromIsz, toIsz, toIsz ? fromLens : value)
                                  : std::nullopt;
        LensHandoverNote::instance().set(viewStays || modeStep ? LensHandover{session->generation(), generation, modeStep} : LensHandover{});
        const float focusBefore = control.appliedFocusDistance.value_or(-1.0f);
        const bool focusGoesOn = viewGoesOn && control.focusMode == FocusControlMode::Continuous && !control.tapAfActive;
        const int cutMode = handsOver || sameReaderSwitch || session->sensorModesUsed() ? 2 : logicalCutMode();
        IncomingControls incoming;
        bool cutSent = false;
        int64_t cutWaitMs = 0;
        uint64_t heldAtSeen = 0;
        int64_t rearmMs = 0;
        // The cut's request failed or found no frame: the lens in use's keys and controls back on the request.
        const auto restoreLensInUse = [&] {
            (void)session->restoreActiveLensKeys(value, diagFn);
            (void)submitRepeatingLocked();
        };
        if (cutMode == 2) {
            // Audit 10, mode 2: no pre-roll. One request moves the RAW target and carries the new lens's controls.
            incoming = incomingControlsLocked(*g, *session);
            // Rawr 17U fork (Minh, Dec 27): from the cut's first frame at the distance it found from here before; the swap's
            // request gives the lens its own autofocus back.
            if (focusGoesOn && incoming.control.focusMode == FocusControlMode::Continuous)
                if (const auto expected = focusHandover.expect(fromLens, value, focusBefore)) {
                    incoming.control.viewfinderFocusHold = std::clamp(*expected, 0.0f, incoming.control.capabilities.minimumFocusDistance);
                    diag("CAMERA_HANDOVER_FOCUS from=" + fromLens + " to=" + value + " fromD=" + std::to_string(focusBefore) +
                         " expectD=" + std::to_string(*expected));
                }
            (void)session->applyGroupLensKeys(value, diagFn);
            if (!sameReaderSwitch) {
                if (!session->setGroupLensTargeted(value, true, diagFn, /*resubmit=*/false)) {
                    (void)session->restoreActiveLensKeys(value, diagFn);
                    return skip("target");
                }
                (void)session->setGroupLensTargeted(fromLens, false, diagFn, /*resubmit=*/false);
            }
            const int64_t c0 = monotonicMs();
            const uint64_t heldAtCut = callbacks.heldRawFrames(generation);
            if (!submitCutLocked(incoming, session, generation, handsOver ? reader : 0)) {
                if (!sameReaderSwitch) {
                    (void)session->setGroupLensTargeted(value, false, diagFn, /*resubmit=*/false);
                    (void)session->setGroupLensTargeted(fromLens, true, diagFn, /*resubmit=*/false);
                }
                restoreLensInUse();
                return skip("cut_submit");
            }
            cutSent = true;
            // Audit 12: the new lens's first frame is paced by the slowest of: the lens in use's frame time, the new
            // lens's manual shutter, the seeded exposure and the lens in use's Rawr AE exposure (up to 200 ms in Photo).
            int64_t cutFrameMs = std::max<int64_t>(frameMs, manualFrameMsFor(incomingControl));
            if (incoming.seed) cutFrameMs = std::max<int64_t>(cutFrameMs, int64_t(incoming.seed >> 24) / 1000000 + 1);
            if (control.rawrAeActive && control.rawrAeExposureTimeNs > 0)
                cutFrameMs = std::max<int64_t>(cutFrameMs, control.rawrAeExposureTimeNs / 1000000 + 1);
            bool cut = waitLogicalCutLocked(lock, generation, heldAtCut, cutFrameMs, stillCurrent);
            cutWaitMs = monotonicMs() - c0;
            rearmMs = monotonicMs() - t0;
            if (!stillCurrent()) {
                logicalCut.pending = false;
                diag("CAMERA_LOGICAL_SWITCH_SUPERSEDED from=" + fromLens + " to=" + value + " stage=cut");
                return false;  // the usual switch (or nothing, once stopped) brings the lens asked for
            }
            if (!cut && (!handsOver || logicalCut.readerTold) && (logicalCut.seen || callbacks.heldRawFrames(generation) > heldAtCut)) {
                // Audit 12: half of it came (its result, or a RAW a few ms late at the deadline): the new lens streams,
                // so the swap goes ahead (a restart from scratch would freeze for ~1 s).
                diag("CAMERA_LOGICAL_CUT_LATE from=" + fromLens + " to=" + value + " waitMs=" +
                     std::to_string(cutWaitMs) + " seen=" + (logicalCut.seen ? "1" : "0"));
                cut = true;
            }
            if (!cut) {
                logicalCut.pending = false;
                if (!sameReaderSwitch) {
                    (void)session->setGroupLensTargeted(fromLens, true, diagFn, /*resubmit=*/false);
                    (void)session->setGroupLensTargeted(value, false, diagFn, /*resubmit=*/false);
                }
                restoreLensInUse();  // the lens in use's controls again
                noteLogicalNoFrameLocked();
                diag("CAMERA_LOGICAL_SWITCH_NO_FRAME from=" + fromLens + " to=" + value + " mode=2 waitMs=" +
                     std::to_string(cutWaitMs) + " seen=" + (logicalCut.seen ? "1" : "0"));
                return false;  // the usual switch (camera 0 again, from scratch)
            }
        } else {
            if (!session->setGroupLensTargeted(value, true, diagFn)) return skip("target");
            const auto arrived = [&] { return callbacks.heldRawFrames(generation) > heldBefore; };
            // ~8 of its frames, longer for a slow manual shutter (review 10: 1.5 s was short of a 1/4 s exposure's).
            const int64_t waitMs =
                std::clamp<int64_t>(8 * frameMs + 50, 300, std::max<int64_t>(1500, 4 * frameMs + 500));
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
            while (stillCurrent() && !arrived() && std::chrono::steady_clock::now() < deadline)
                captureChanged.wait_for(lock, std::chrono::milliseconds(4));  // results wake it; frames are polled
            rearmMs = monotonicMs() - t0;
            if (!stillCurrent()) {
                diag("CAMERA_LOGICAL_SWITCH_SUPERSEDED from=" + fromLens + " to=" + value);
                return false;  // the usual switch (or nothing, once stopped) brings the lens asked for
            }
            if (!arrived()) {
                (void)session->setGroupLensTargeted(value, false, diagFn);
                noteLogicalNoFrameLocked();
                diag("CAMERA_LOGICAL_SWITCH_NO_FRAME from=" + fromLens + " to=" + value + " waitMs=" +
                     std::to_string(rearmMs));
                return false;  // the usual switch (camera 0 again, from scratch)
            }
            if (cutMode == 1) {
                // Audit 10, mode 1: the pre-roll warmed the new sensor's 3A. Now one request with its controls and
                // seeded Rawr AE, both RAW targets still on; the lens in use stays on screen until the new lens's
                // first result from it (the lens in use's frames from it on carry the new exposure: not shown).
                const CameraDeviceSession::GroupLens* cutLens = session->groupLens(value);
                if (!cutLens) return skip("not_in_group");
                incoming = incomingControlsLocked(*cutLens, *session);
                (void)session->applyGroupLensKeys(value, diagFn);  // the tele's optics position from the cut's frame
                const int64_t c0 = monotonicMs();
                const uint64_t heldAtCut = callbacks.heldRawFrames(generation);
                if (submitCutLocked(incoming, session, generation)) {
                    cutSent = true;
                    const bool cut = waitLogicalCutLocked(lock, generation, heldAtCut, frameMs, stillCurrent);
                    cutWaitMs = monotonicMs() - c0;
                    if (!stillCurrent()) {
                        logicalCut.pending = false;
                        diag("CAMERA_LOGICAL_SWITCH_SUPERSEDED from=" + fromLens + " to=" + value + " stage=cut");
                        return false;  // as the pre-roll's: the usual switch brings the lens asked for
                    }
                    if (!cut)
                        diag("CAMERA_LOGICAL_CUT_TIMEOUT from=" + fromLens + " to=" + value +
                             " waitMs=" + std::to_string(cutWaitMs));  // the swap goes ahead: today's
                } else {
                    (void)session->restoreActiveLensKeys(value, diagFn);  // the activation below moves them
                    diag("CAMERA_LOGICAL_CUT_SKIP from=" + fromLens + " to=" + value + " reason=submit");
                }
            }
        }
        if (cutSent) {
            heldAtSeen = callbacks.heldRawFrames(generation);
            diag("CAMERA_LOGICAL_CUT from=" + fromLens + " to=" + value + " mode=" + std::to_string(cutMode) +
                 " serial=" + std::to_string(logicalCut.serial) + " waitMs=" + std::to_string(cutWaitMs) +
                 " seen=" + (logicalCut.seen ? "1" : "0") + " seenTsNs=" + std::to_string(logicalCut.seenTimestampNs) +
                 " hiddenOld=" + std::to_string(logicalCut.hiddenOld) + " earlyNew=" +
                 std::to_string(logicalCut.earlyNew) + " deferred=" + (logicalCut.deferredSubmit ? "1" : "0") +
                 " seed=" + std::to_string(incoming.seed >> 24) + "ns/iso" + std::to_string(incoming.seed & 0xFFFFFFu));
        }
        logicalCut.pending = false;  // before the activation: from here results are matched by generation alone
        const int64_t s0 = monotonicMs();
        if (!session->activateGroupLens(value, diagFn)) {
            if (cutMode == 2) (void)session->setGroupLensTargeted(fromLens, true, diagFn, /*resubmit=*/false);
            if (cutSent) {
                (void)session->setGroupLensTargeted(value, false, diagFn, /*resubmit=*/false);
                restoreLensInUse();  // the cut left the new lens's controls on the request
            } else {
                (void)session->setGroupLensTargeted(value, false, diagFn);
            }
            return skip("activate");
        }
        // The lens in use's controls are remembered under its camera; the incoming lens's come back (or start fresh).
        // Review 10: the AE seed prepareControlForRouteLocked computes stays (it was reset after it).
        rawrAePending.store(0, std::memory_order_relaxed);
        prepareControlForRouteLocked(route, *session, &incomingControl);
        if (cutSent && incoming.seed && control.exposureMode != ExposureControlMode::Manual) {
            // Audit 10: what the cut request sent; the swap's submit below must not change the exposure again.
            control.rawrAeActive = true;
            control.rawrAeExposureTimeNs = incoming.control.rawrAeExposureTimeNs;
            control.rawrAeSensitivity = incoming.control.rawrAeSensitivity;
        }
        activeRoute = route;
        lensId = value;
        stillExposureGuard.setActive(session->generation());
        results.reset();
        syncSensitivityCacheLocked();  // audit 10: the lens's ISO coordinate, known from before
        sensitivityStartup.reset();
        publishRawrAeContextLocked(rawrAeEligibleLocked());
        if (cutSent && incoming.seed && control.exposureMode != ExposureControlMode::Manual) {
            // Audit 10: kept until the new lens's Rawr AE solves, set after the context
            // names the new lens (frame-lane steps of the lens left are ignored from there).
            rawrAePending.store(incoming.seed, std::memory_order_relaxed);
            cutSeed = incoming.seed;
            cutSeedFrom = fromLens;
            cutSeedTo = value;
            cutSeedAtMs = monotonicMs();
        } else {
            cutSeedAtMs = -1;
        }
        focusControls.reset(control);
        preparingFocus = false;
        retainFullSizeFocus = false;
        pendingFocus = {};
        pendingFocusMode = {};
        fullSizeFocusDistance.reset();
        focusHoldFramesLeft = 0;
        fullSizeBurstLimit = route.mergeFrameLimit;
        fullSizeBurstSequential = route.mergeFramesOneByOne;
        ladderGeneration.store(0, std::memory_order_release);
        publishProfileLocked();
        captureChanged.notify_all();
        const uint64_t newGeneration = session->generation();
        const auto newContext = session->cameraContext();
        const auto newCapabilities = control.capabilities;
        lock.unlock();
        bool configured = false, promoted = false;
        try {
            configured = callbacks.configurePreview(newGeneration, *newContext, newCapabilities);
            promoted = configured && callbacks.promoteStandbyRawWindow(newGeneration);
        } catch (...) {
        }
        releaseDigitalZoomHold(zoomHoldTap);
        lock.lock();
        if (!stillCurrentAfterSwap(session, sessionGeneration, value)) {
            diag("CAMERA_LOGICAL_SWITCH_SUPERSEDED from=" + fromLens + " to=" + value + " stage=promote");
            return true;  // lensId is the new lens already: whatever took the session starts it
        }
        // The lens left behind stops: its RAW off the request, which goes out once with the new lens's controls.
        // Mode 2's cut took it off already.
        if (cutMode != 2 || !cutSent)
            (void)session->setGroupLensTargeted(fromLens, false, diagFn, /*resubmit=*/false);
        logicalLeftAtMs[fromLens] = monotonicMs();
        focusLesson = {fromLens, value, focusBefore, focusGoesOn && focusBefore >= 0.0f ? monotonicMs() : -1};
        (void)session->applyOpticalZoomCode(diagFn);  // the tele, moved since: nothing without a position set
        switchBlocksCaptures = false;  // submitRepeatingLocked sends what a capture would copy from now on
        const bool submitted = submitRepeatingLocked();
        diag("CAMERA_LOGICAL_SWITCH_DONE from=" + fromLens + " to=" + value + " generation=" +
             std::to_string(newGeneration) + " rearmMs=" + std::to_string(rearmMs) + " cutMs=" +
             std::to_string(cutWaitMs) + " swapMs=" + std::to_string(monotonicMs() - s0) + " lostNew=" +
             std::to_string(cutSent ? callbacks.heldRawFrames(newGeneration) - heldAtSeen : uint64_t{0}) +
             " promoted=" + (promoted ? "1" : "0") + " submitted=" + (submitted ? "1" : "0"));
        if (!promoted || !submitted) restartCurrentLensLocked(lock, "CAMERA_LOGICAL_RECOVER");
        return true;
    }
    struct LogicalStart {
        std::vector<CameraDeviceSession::GroupLens> group;
        std::vector<std::pair<uint64_t, std::shared_ptr<const metadata::CameraContextMetadata>>> stages;
        bool on = false;
    };
    // ---- From Steve (his patch v70, Dec 27; Rawr 17U fork): the sensor's modes inside camera 0. His probe 2: 0.12-0.16 s
    // without a new frame each way; one lens asked for at a time (1x ISZ beside the 0.6x stops the camera).
    std::map<uint64_t, imaging::ReaderLensTag> readerLens;  // by reader: whose results come from it, as the engine's frames
    bool sameReaderSwitch = false;  // the switch under way changes the sensor mode only
    std::optional<double> handoverStepEv;  // LensHandover.h: the switch under way, between lenses showing the same view
    FocusHandover focusHandover;
    struct {
        std::string from, to;
        float fromFocus = -1.0f;
        int64_t atMs = -1;
    } focusLesson;
    // The part of the scene a lens shows, as the zoom counts it.
    double handoverView(const LensRoute& r) const {
        // By its layout: sharedInSensorZoom is about a lens as the profile has it, and says no to camera 0's own route, with its
        // physical camera named. An in-sensor zoom counted as half its zoom, so nothing was handed over (Dec 28).
        const double sensor = r.sensorLayoutBlock == 2 ? 2.0 : 1.0;
        return lensBaseZoom(r.physicalCameraId, deviceSession.opticalZoomCodeOf(r)) * sensor * double(digitalZoomAsked(r.lensId));
    }
    void learnFocusLocked() {
        if (focusLesson.atMs < 0 || monotonicMs() - focusLesson.atMs < 1200) return;
        const auto lesson = focusLesson;
        focusLesson.atMs = -1;
        if (lensId != lesson.to || control.focusMode != FocusControlMode::Continuous || control.tapAfActive ||
            !control.appliedFocusDistance || control.lensState.value_or(1) != 0)
            return;
        focusHandover.learn(lesson.from, lesson.to, lesson.fromFocus, *control.appliedFocusDistance);
        diag("CAMERA_HANDOVER_FOCUS_LEARNED from=" + lesson.from + " to=" + lesson.to + " fromD=" +
             std::to_string(lesson.fromFocus) + " toD=" + std::to_string(*control.appliedFocusDistance));
    }
    // A result's lens: the one whose sensor mode ran at its time.
    uint64_t resultLens(uint64_t generation, const ACameraMetadata* result) {
        if (readerLens.empty() || !result || !grouped()) return generation;
        uint64_t reader = generation == deviceSession.generation() ? deviceSession.readerBase() : 0;
        for (const auto& g : deviceSession.groupLenses())
            if (g.generation == generation || g.readerBase == generation) reader = g.readerBase;
        if (generation == deviceSession.readerBase()) reader = generation;
        const auto it = readerLens.find(reader);
        ACameraMetadata_const_entry ts{};
        if (it == readerLens.end() || ACameraMetadata_getConstEntry(result, ACAMERA_SENSOR_TIMESTAMP, &ts) != ACAMERA_OK ||
            ts.count == 0)
            return generation;
        return it->second.of(reader, ts.data.i64[0]);
    }
    // The cut's first exposure began: its reader carries the new lens from here (a little earlier, as the two clocks of a
    // logical and a physical camera may differ by milliseconds; no frame is near, the mode change takes 100 ms and more).
    void cutStartedLocked(const CameraRequest* request, int64_t sensorTimestamp) {
        if (!logicalCutActiveLocked() || logicalCut.reader == 0 || logicalCut.readerTold || sensorTimestamp <= 0) return;
        void* userContext = nullptr;
        if (!request || request->userContext(&userContext) != ACAMERA_OK || !userContext) return;
        if (static_cast<const CameraRequestProvenance*>(userContext)->requestSerial < logicalCut.serial) return;
        const int64_t from = sensorTimestamp - 10'000'000;
        readerLens[logicalCut.reader].follow(logicalCut.generation, from);
        callbacks.readerCarries(logicalCut.reader, logicalCut.generation, from);
        logicalCut.readerTold = true;
    }
    // logicalModesFor, as camera 0 starts; they need no reader of their own.
    void addSensorModes(LogicalStart& start, const LensRoute& main, const std::vector<LensRoute>& group) {
        for (const auto& want : logicalModesFor(main, group)) {
            CameraDeviceSession probe;
            const auto chosen = probe.select(want, [this](const std::string& line) { diag(line); }, /*retry=*/true);
            if (!chosen) continue;
            auto g = probe.takeSelectedAsGroupLens(*chosen);
            g.sharesReader = true;
            start.group.push_back(std::move(g));
            diag("CAMERA_ZERO_MODE_READY lens=" + want.lensId);
        }
    }
    // Each control tick. 60 fps has sensor modes of its own: it starts from a session that never named one. True: restarted.
    bool sensorModesTickLocked(std::unique_lock<std::mutex>& lock) {
        if (!grouped() || !active || starting || shutDown || logicalSwitching || !deviceSession.hasSession() ||
            logicalWatchGeneration.load(std::memory_order_acquire) != 0 || !deviceSession.sensorModesUsed() ||
            sensorModesAllowed() || cadencePolicy.recording() || captureBusyLocked())
            return false;
        restartCurrentLensLocked(lock, "CAMERA_MODES_CLEAR");
        return true;
    }
    bool stillCurrentAfterSwap(const CameraDeviceSession* session, uint64_t sessionGeneration,
                               const std::string& lens) const {
        return active && !shutDown && lensId == lens && &deviceSession == session &&
               session->sessionGeneration() == sessionGeneration;
    }

    // Closes and opens the lens in use again.
    void restartCurrentLensLocked(std::unique_lock<std::mutex>& lock, const char* prefix) {
        if (!active || shutDown) return;
        diag(std::string(prefix) + " lens=" + lensId);
        active = false;
        if (!retireSessionLocked(lock, std::chrono::seconds(3), prefix)) forceRetireSessionLocked(lock, prefix);
        teardownCameraResourcesLocked(lock);
        active = true;
        startLocked(lock);
    }
    int lensSwitchModeSeen = -1;
    int64_t lensSwitchModeSeenMs = 0;
    int lensSwitchModeStarted = 1;    // the setting the running session was started with
    // Lens switch set to Classic or Seamless while the camera runs: this lens starts again that way, so that the next switch
    // already is the one chosen. True: restarted.
    bool lensSwitchModeChangedLocked(std::unique_lock<std::mutex>& lock) {
        const int mode = lensSwitchMode();
        if (mode == lensSwitchModeStarted) lensSwitchModeSeen = mode;
        if (mode == lensSwitchModeStarted || !active || starting || shutDown || logicalSwitching) return false;
        if (cadencePolicy.recording() || captureBusyLocked()) return false;  // once it is over
        // The lens bar changes side with the setting, so a lens switch of its own is on its way: only without one.
        const int64_t now = monotonicMs();
        if (lensSwitchModeSeen != mode) {
            lensSwitchModeSeen = mode;
            lensSwitchModeSeenMs = now;
        }
        if (now - lensSwitchModeSeenMs < 600) return false;
        lensSwitchModeStarted = mode;
        const auto route = selectedRouteLocked();
        const bool wantGroup = route && !logicalGroupFor(*route).empty();
        if (wantGroup == grouped()) return false;
        restartCurrentLensLocked(lock, "CAMERA_LENS_SWITCH_MODE");
        return true;
    }
    int lensSwitchMode() const { return lensSwitchModeSetting().load(std::memory_order_relaxed); }

    // ---- The calls NativeCameraController.cpp makes. Each does nothing while camera 0 is not in use.

    // setLens. True: the switch is done, or something else took the camera meanwhile. False: the usual switch.
    bool switchInCameraZeroLocked(std::unique_lock<std::mutex>& lock, const std::string& value) {
        if (!grouped()) return false;
        // Video above 30 fps: DCG, DSG and the in-sensor zoom open their own camera.
        if (const auto* g = deviceSession.groupLens(value); g && namesSensorMode(g->route) && !sensorModesAllowed())
            return false;
        if (logicalSwitchLocked(lock, value)) return true;
        return lensId == value || !active || shutDown;
    }
    // Video: the other lenses' recording stages, built before their first switch (each once; asking again is cheap).
    void prepareLens(const std::string& value) {
        std::unique_lock<std::mutex> lock(mutex);
        const auto* g = grouped() ? deviceSession.groupLens(value) : nullptr;
        if (!g || !g->context || !callbacks.prepareGroupLens) return;
        const uint64_t generation = g->generation;
        const auto context = g->context;
        lock.unlock();
        callbacks.prepareGroupLens(generation, *context);
    }
    // setProfile: camera 0's other lenses run the routes they started with; a changed one forms the group again.
    std::vector<std::string> groupRoutesLocked() const {
        std::vector<std::string> routes;
        if (grouped())
            for (const auto& g : deviceSession.groupLenses()) {
                const auto route = routeForLens(profile, g.route.lensId);
                routes.push_back(route ? describeRoute(*route) : std::string());
            }
        return routes;
    }
    bool restartForGroupChangeLocked(std::unique_lock<std::mutex>& lock, const std::vector<std::string>& groupRoutesBefore) {
        if (!active || !grouped()) return false;
        const auto& lenses = deviceSession.groupLenses();
        bool changed = lenses.size() != groupRoutesBefore.size();
        // Audit 12: a lens the edit made eligible (or took out) changes the group camera 0 would form now.
        // On an in-sensor zoom lens there is nothing to compare: a start there takes its own camera.
        if (!changed && activeRoute && activeRoute->sensorLayoutBlock == 1) {
            std::set<std::string> running, wanted;
            running.insert(activeRoute->lensId);
            for (const auto& l : lenses) running.insert(l.route.lensId);
            if (const auto mainRoute = routeForLens(profile, lensId)) {
                const auto group = logicalGroupFor(*mainRoute);
                if (!group.empty()) wanted.insert(mainRoute->lensId);
                for (const auto& other : group) wanted.insert(other.lensId);
                for (const auto& other : logicalModesFor(*mainRoute, group)) wanted.insert(other.lensId);
            }
            changed = running != wanted;
        }
        for (size_t i = 0; !changed && i < lenses.size(); ++i) {
            const auto route = routeForLens(profile, lenses[i].route.lensId);
            changed = !route || describeRoute(*route) != groupRoutesBefore[i] ||
                      (!logicalLensEligible(*route) && !sharedInSensorZoom(*route));
        }
        if (changed) restartCurrentLensLocked(lock, "CAMERA_LOGICAL_PROFILE_RESTART");
        return changed;
    }
    // startLocked, in its order. The other lenses first (their characteristics only); any refused, the lens starts on
    // its own camera.
    void selectGroupLocked(LogicalStart& start, LensRoute& requestedRoute) {
        auto& group = start.group;
        try {
            for (const auto& want : logicalGroupFor(requestedRoute)) {
                CameraDeviceSession probe;
                const auto chosen = probe.select(want, [this](const std::string& line) { diag(line); }, /*retry=*/true);
                if (!chosen) {
                    diag("CAMERA_LOGICAL_GROUP_REFUSED lens=" + want.lensId + " reason=select");
                    group.clear();
                    break;
                }
                group.push_back(probe.takeSelectedAsGroupLens(*chosen));
            }
        } catch (...) {
            diag("CAMERA_LOGICAL_GROUP_REFUSED lens=" + requestedRoute.lensId + " reason=exception");
            group.clear();
        }
        if (!group.empty()) addSensorModes(start, requestedRoute, logicalGroupFor(requestedRoute));
        start.on = !group.empty();
        if (start.on) requestedRoute = logicalRouteFor(requestedRoute);
    }
    // Lock let go: each other lens's reader beside the viewfinder's (it holds their frames until a switch).
    void createGroupWindows(LogicalStart& start) {
        for (auto& g : start.group) {
            if (g.sharesReader) continue;
            if (!callbacks.createStandbyRawWindow) break;
            g.window = callbacks.createStandbyRawWindow(g.generation, g.route.stream.width, g.route.stream.height,
                                                        g.route.stream.format);
            if (!g.window) break;
        }
        if (std::all_of(start.group.begin(), start.group.end(), [](const auto& g) { return g.sharesReader || g.window != nullptr; }))
            return;
        // Camera 0 with this lens alone: switches take the usual path, and the next start its own camera.
        diag("CAMERA_LOGICAL_GROUP_REFUSED lens=" + start.group.front().route.lensId + " reason=reader");
        logicalReaderRefused.store(true, std::memory_order_relaxed);
        destroyGroupWindows(start);
    }
    void destroyGroupWindows(LogicalStart& start) {  // lock let go
        for (auto& g : start.group)
            if (g.window && callbacks.destroyRawWindow) callbacks.destroyRawWindow(g.generation);
        start.group.clear();
    }
    std::atomic<bool> logicalReaderRefused{false};
    void handGroupToSessionLocked(LogicalStart& start, const LensRoute& route) {
        if (logicalReaderRefused.exchange(false)) logicalRouteFailed = true;
        activeRoute = route;
        readerLens.clear();
        std::string lenses;
        for (const auto& g : start.group) {
            start.stages.emplace_back(g.generation, g.context);
            lenses += (lenses.empty() ? "" : ",") + g.route.lensId;
        }
        if (start.on)
            diag("CAMERA_LOGICAL_START lens=" + route.lensId + " physicalCameraId=" + route.physicalCameraId +
                 " group=" + (lenses.empty() ? std::string("none") : lenses));
        deviceSession.setGroupLenses(std::move(start.group));  // the session owns their readers from here (release)
    }
    // The layout refused: every lens on its own camera for the rest of the run. Not when the camera died while
    // configuring (evicted, provider restart).
    bool startWithoutCameraZeroLocked(std::unique_lock<std::mutex>& lock, const LogicalStart& start, bool opened) {
        if (!start.on || !opened || deadDeviceGeneration == deviceSession.generation()) return false;
        logicalRouteFailed = true;
        diag("CAMERA_LOGICAL_FALLBACK lens=" + lensId + " reason=session");
        rollbackCameraStartLocked(lock, "logical_session_rejected");
        if (shutDown) return true;
        active = true;
        startLocked(lock);
        return true;
    }
    void cameraZeroStartedLocked(std::unique_lock<std::mutex>& lock, const LogicalStart& start) {
        if (start.on) {
            logicalWatchUntilMs = monotonicMs() + 2500 + std::min<int64_t>(manualFrameMsFor(control) * 4, 4000);
            logicalWatchGeneration.store(deviceSession.generation(), std::memory_order_release);
        } else {
            logicalWatchGeneration.store(0, std::memory_order_release);
        }
        // The AE context names this camera now, not at the next 100 ms tick: until then its frames counted as another
        // lens's (no residual, steps dropped: dark or bright first frames on every restart).
        publishRawrAeContextLocked(rawrAeEligibleLocked());
        if (start.stages.empty() || !callbacks.prepareGroupLens) return;
        lock.unlock();
        for (const auto& [generation, context] : start.stages)
            if (context) callbacks.prepareGroupLens(generation, *context);
        lock.lock();
    }
    // cameraCaptureCompleted. True: a result of the cut that nothing else may see.
    bool cutTakesResultLocked(uint64_t callbackGeneration, const CameraRequest* requestCopy, const ACameraMetadata* result) {
        // Rawr 17U fork (Dec 23, audit 10), camera 0 cut: before its swap the incoming lens's results only say when the
        // cut request's frames arrive; the lens in use's frames from that request on carry the incoming lens's
        // controls: not shown (no metadata, their RAW is trimmed unpaired) and kept out of control's applied state,
        // AF/AE and the sensitivity startup. Provenance is read only while the session that owns it is the one cutting.
        // Final review: only results of the two lenses the cut watches (a late result of a session still closing
        // may carry a provenance pointer already freed).
        if (result && logicalCutActiveLocked() &&
            (callbackGeneration == logicalCut.generation || callbackGeneration == deviceSession.generation())) {
            void* userContext = nullptr;
            const auto* provenance = requestCopy && requestCopy->userContext(&userContext) == ACAMERA_OK && userContext
                                         ? static_cast<const CameraRequestProvenance*>(userContext)
                                         : nullptr;
            const bool cutRequest = provenance && provenance->requestSerial >= logicalCut.serial;
            if (callbackGeneration == logicalCut.generation) {
                if (cutRequest && !logicalCut.seen) {
                    logicalCut.seen = true;
                    ACameraMetadata_const_entry ts{};
                    if (ACameraMetadata_getConstEntry(result, ACAMERA_SENSOR_TIMESTAMP, &ts) == ACAMERA_OK && ts.count)
                        logicalCut.seenTimestampNs = ts.data.i64[0];
                    captureChanged.notify_all();
                } else if (!cutRequest) {
                    ++logicalCut.earlyNew;
                }
                return true;
            }
            // Audit 11: not while a still waits for a frame of the lens in use (it would fail on the new lens's).
            if (callbackGeneration == deviceSession.generation() && cutRequest &&
                stillCapturesInFlight().load(std::memory_order_relaxed) == 0) {
                ++logicalCut.hiddenOld;
                return true;
            }
        }
        return false;
    }
    // tickControls. True: this tick is over.
    bool cameraZeroTickLocked(std::unique_lock<std::mutex>& lock, int64_t nowMs) {
        // Rawr 17U fork (Dec 23, audit 10): the camera 0 cut is short (capped, ~250 ms at 60 fps); its swap submits the
        // state as it stands when it ends.
        if (logicalCutActiveLocked()) return true;
        if (lensSwitchModeChangedLocked(lock)) return true;
        if (sensorModesTickLocked(lock)) return true;
        learnFocusLocked();
        if (cutSeedAtMs >= 0 && monotonicMs() - cutSeedAtMs >= 500) {
            if (lensId == cutSeedTo && control.rawrAeActive && cutSeed && control.rawrAeExposureTimeNs > 0 &&
                control.rawrAeSensitivity > 0) {
                const double seedLog = std::log2(double(cutSeed >> 24) * double(cutSeed & 0xFFFFFFu));
                const double nowLog =
                    std::log2(double(control.rawrAeExposureTimeNs) * double(control.rawrAeSensitivity));
                diag("CAMERA_LOGICAL_SEED_RESIDUAL from=" + cutSeedFrom + " to=" + cutSeedTo + " ev=" +
                     std::to_string(nowLog - seedLog));
            }
            cutSeedAtMs = -1;
        }
        // Rawr 17U fork (Dec 23 audit): a long exposure on the repeating session clears its tag only on its last
        // paired frame; one frame the pairer dropped left it set for good, and captureBusyLocked() with it (no
        // lens switched any more). It expires 3 s past its hold.
        if (const int64_t submit = longExposureSubmitMs.load(std::memory_order_relaxed);
            longExposureTag.load(std::memory_order_relaxed) != 0 && submit >= 0 && !fullSizeSequence.busy() &&
            // Audit 9: twice its estimate past the hold (a HAL's long-exposure post-process outran 3 s; a capture still
            // running, not busy, could be restarted under it).
            monotonicMs() - submit > 2 * longExposureTotalMs.load(std::memory_order_relaxed) + 3000) {
            diag("CAMERA_LONG_EXPOSURE_EXPIRED tag=" + std::to_string(longExposureTag.load(std::memory_order_relaxed)));
            longExposureTag.store(0, std::memory_order_relaxed);
            longExposureStartMs.store(-1, std::memory_order_relaxed);
            longExposureSubmitMs.store(-1, std::memory_order_relaxed);
        }
        if (const auto watched = logicalWatchGeneration.load(std::memory_order_acquire);
            watched != 0 && nowMs > logicalWatchUntilMs && active && !starting && !shutDown) {
            logicalWatchGeneration.store(0, std::memory_order_release);
            if (watched == deviceSession.generation() &&
                (deviceSession.grouped() || (activeRoute && activeRoute->logicalGroup))) {
                logicalRouteFailed = true;
                diag("CAMERA_LOGICAL_FALLBACK lens=" + lensId + " reason=no_first_frame");
                restartCurrentLensLocked(lock, "CAMERA_LOGICAL_NO_FIRST_FRAME");
                return true;
            }
        }
        // Rawr 17U fork (Dec 23, audit 11): front PIP/DUAL turned on while camera 0 runs. The front camera opens ~1.2 s
        // later beside it; the back goes to its own camera first (logicalGroupFor refuses camera 0 while PIP is on).
        if (rawrcam::video::pip::enabled() && deviceSession.grouped() && active && !starting && !shutDown &&
            !cadencePolicy.recording() && !captureBusyLocked() && !logicalSwitching) {
            diag("CAMERA_LOGICAL_PIP lens=" + lensId);
            restartCurrentLensLocked(lock, "CAMERA_LOGICAL_PIP");
            return true;
        }
        return false;
    }

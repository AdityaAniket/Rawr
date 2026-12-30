// Camera 0 on the 17 Ultra, the session's side: its other lenses, and moving the request from one to another. From
// mikebilly's PR #21 (utalpt/rawr). Members of CameraDeviceSession, included by CameraDeviceSession.cpp: kept in a file
// of their own, as logical/CameraZero.inl.
CameraControlState CameraDeviceSession::physicalInitialControls(const LensRoute& route) const {
    CameraControlState state = readInitialCameraControlState(characteristics_, route, generation_);
    if (route.physicalCameraId.empty()) return state;
    state.capabilities.cameraId = route.physicalCameraId;  // its controls are remembered per lens, not per camera 0
    if (!manager_) return state;
    ACameraMetadata* physical = nullptr;
    if (!ok(ACameraManager_getCameraCharacteristics(manager_, route.physicalCameraId.c_str(), &physical)) || !physical)
        return state;
    // The lens's own sensor and optics limits; modes, ranges and the rest stay the logical camera's (what its
    // requests are checked against).
    const CameraControlState own = readInitialCameraControlState(physical, route, generation_);
    ACameraMetadata_free(physical);
    auto& c = state.capabilities;
    const auto& o = own.capabilities;
    // The request goes to camera 0, which checks it against its own ranges: the lens's limits within those.
    if (o.sensitivityMax > 0 && std::max(c.sensitivityMin, o.sensitivityMin) <= std::min(c.sensitivityMax, o.sensitivityMax)) {
        // Rawr 17U fork: the lens's own lowest ISO, below camera 0's 50 (17U: tele 20, 0.6x 25). Seen on the phone: the
        // camera's results give both.
        if (o.sensitivityMin > 0) c.sensitivityMin = o.sensitivityMin;
        c.sensitivityMax = std::min(c.sensitivityMax, o.sensitivityMax);
        c.advertisedSensitivityMax = std::min(c.advertisedSensitivityMax, o.advertisedSensitivityMax);
    }
    if (o.exposureTimeMaxNs > 0 &&
        std::max(c.exposureTimeMinNs, o.exposureTimeMinNs) <= std::min(c.exposureTimeMaxNs, o.exposureTimeMaxNs)) {
        c.exposureTimeMinNs = std::max(c.exposureTimeMinNs, o.exposureTimeMinNs);
        c.exposureTimeMaxNs = std::min(c.exposureTimeMaxNs, o.exposureTimeMaxNs);
        c.advertisedExposureTimeMaxNs = std::min(c.advertisedExposureTimeMaxNs, o.advertisedExposureTimeMaxNs);
    }
    if (o.maxFrameDurationNs > 0) c.maxFrameDurationNs = std::min(c.maxFrameDurationNs, o.maxFrameDurationNs);
    if (o.aperture > 0.0f) c.aperture = o.aperture;
    c.minimumFocusDistance = o.minimumFocusDistance;
    c.hyperfocalDistance = o.hyperfocalDistance;
    c.manualFocusSupported = o.manualFocusSupported;
    c.focusDistanceReadoutTrustworthy = o.focusDistanceReadoutTrustworthy;
    c.oisSupported = o.oisSupported;
    c.tapAfSupported = o.tapAfSupported;
    return state;
}
void CameraDeviceSession::noteSensorMode(const LensRoute& route) {
    if (namesSensorMode(route)) sensorModesUsed_ = true;
}
void CameraDeviceSession::resolveSharedReaders() {
    if (groupLenses_.empty() || !viewfinderRoute_) return;
    if (readerBase_ == 0) readerBase_ = generation_;
    noteSensorMode(*viewfinderRoute_);
    for (auto& g : groupLenses_)
        if (!g.sharesReader && g.readerBase == 0) g.readerBase = g.generation;
    for (auto& g : groupLenses_) {
        if (!g.sharesReader || g.window) continue;
        if (viewfinderRoute_->physicalCameraId == g.route.physicalCameraId) {
            g.window = rawWindow_;
            g.readerBase = readerBase_;
            continue;
        }
        for (const auto& other : groupLenses_)
            if (!other.sharesReader && other.route.physicalCameraId == g.route.physicalCameraId) {
                g.window = other.window;
                g.readerBase = other.readerBase;
            }
    }
}
bool CameraDeviceSession::sharesEarlierReader(const GroupLens& g) const {
    if (!g.window) return false;
    if (g.window == rawWindow_) return true;
    for (const auto& other : groupLenses_) {
        if (&other == &g) return false;
        if (other.window == g.window) return true;
    }
    return false;
}
CameraDeviceSession::GroupLens CameraDeviceSession::takeSelectedAsGroupLens(const LensRoute& selected) const {
    GroupLens g;
    g.route = selected;
    g.generation = generation_;
    g.context = cameraContext_;
    g.staticLevels = staticLevelsForStream(selected, false);
    g.captureStaticLevels = staticLevelsForStream(selected, true);
    g.control = physicalInitialControls(selected);
    return g;
}
bool CameraDeviceSession::setGroupLensTargeted(const std::string& lensId, bool targeted, const Diagnostic& diag,
                                               bool resubmit) {
    if (!session_ || !request_) return false;
    ANativeWindow* window = nullptr;
    if (viewfinderRoute_ && viewfinderRoute_->lensId == lensId) window = rawWindow_;
    for (const auto& g : groupLenses_)
        if (g.route.lensId == lensId) window = g.window;
    if (!window) return false;
    RequestStatus s = targeted ? request_->addTarget(window) : request_->removeTarget(window);
    if (!ok(s)) {
        diag("CAMERA_LOGICAL_TARGET lens=" + lensId + " targeted=" + (targeted ? "1" : "0") +
             " stage=target status=" + statusText(s));
        return false;
    }
    if (!resubmit) return true;  // the caller's next submit sends it
    int sequenceId = 0;
    s = session_->setRepeating(*request_, &sequenceId);
    if (!ok(s)) {
        (void)(targeted ? request_->removeTarget(window) : request_->addTarget(window));
        diag("CAMERA_LOGICAL_TARGET lens=" + lensId + " targeted=" + (targeted ? "1" : "0") +
             " stage=repeating status=" + statusText(s));
        return false;
    }
    return true;
}
std::optional<LensRoute> CameraDeviceSession::activateGroupLens(const std::string& lensId, const Diagnostic& diag) {
    if (!viewfinderRoute_ || !cameraContext_) return std::nullopt;
    auto it = std::find_if(groupLenses_.begin(), groupLenses_.end(),
                           [&](const GroupLens& g) { return g.route.lensId == lensId; });
    if (it == groupLenses_.end()) return std::nullopt;
    GroupLens out;
    out.route = *viewfinderRoute_;
    out.generation = generation_;
    out.context = cameraContext_;
    out.window = rawWindow_;
    out.readerBase = readerBase_;
    out.staticLevels = staticLevels_;
    out.captureStaticLevels = captureStaticLevels_;
    // Its own limits: known from its last activation, else read now (generation_ is still its own here).
    out.control = activeLensControl_ ? *activeLensControl_ : physicalInitialControls(out.route);
    activeLensControl_ = it->control;
    GroupLens in = std::move(*it);
    *it = std::move(out);
    const LensRoute leaving = it->route;
    viewfinderRoute_ = in.route;
    generation_ = in.generation;
    readerGeneration_ = in.generation;
    cameraContext_ = in.context;
    rawWindow_ = in.window;
    if (in.readerBase) readerBase_ = in.readerBase;
    noteSensorMode(in.route);
    staticLevels_ = in.staticLevels;
    captureStaticLevels_ = in.captureStaticLevels;
    if (sessionContext_) sessionContext_->lensGeneration.store(generation_, std::memory_order_release);
    if (deviceContext_) deviceContext_->generation.store(generation_, std::memory_order_release);
    // Its request-scope keys (the tele's optics position) on the request, the lens left's off it (one request for
    // every lens: the tele's zoom code stayed on the 1x's frames); the next submit sends them.
    if (request_) {
        const auto keys = keysForLens(in.route);
        const int cleared = clearCameraKeySettings(request_.get(), characteristics_, resultKeys_, keys,
                                                   in.route.cameraId.c_str(), CameraKeySetting::Scope::Request);
        if (cleared > 0) diag("CAMERA_LOGICAL_KEYS_CLEARED lens=" + leaving.lensId + " count=" + std::to_string(cleared));
        (void)applyCameraKeySettings(request_.get(), characteristics_, keys, in.route.cameraId.c_str(),
                                     CameraKeySetting::Scope::Request, "lens", diag);
        resultKeys_ = keys;
        resultKeysLensId_ = in.route.lensId;
        resultKeysCameraId_ = in.route.cameraId;
        resultKeysPending_ = !resultKeys_.empty();
    }
    diag("CAMERA_LOGICAL_ACTIVE lens=" + in.route.lensId + " physicalCameraId=" + in.route.physicalCameraId +
         " generation=" + std::to_string(generation_) + " from=" + leaving.lensId);
    return leaving;
}
bool CameraDeviceSession::applyGroupLensKeys(const std::string& lensId, const Diagnostic& diag) {
    if (!request_) return false;
    for (const auto& g : groupLenses_) {
        if (g.route.lensId != lensId) continue;
        noteSensorMode(g.route);
        const auto keys = keysForLens(g.route);
        // The lens in use's off too, as activateGroupLens does: its frames from the cut request on are not shown.
        const int cleared = clearCameraKeySettings(request_.get(), characteristics_, resultKeys_, keys,
                                                   g.route.cameraId.c_str(), CameraKeySetting::Scope::Request);
        if (cleared > 0) diag("CAMERA_LOGICAL_KEYS_CLEARED lens=" + resultKeysLensId_ + " count=" +
                              std::to_string(cleared) + " stage=cut");
        if (keys.empty()) return true;
        const auto applied = applyCameraKeySettings(request_.get(), characteristics_, keys, g.route.cameraId.c_str(),
                                                    CameraKeySetting::Scope::Request, "lens", diag);
        return applied.failures.empty();
    }
    return false;
}
bool CameraDeviceSession::restoreActiveLensKeys(const std::string& lensId, const Diagnostic& diag) {
    if (!request_) return false;
    for (const auto& g : groupLenses_) {
        if (g.route.lensId != lensId) continue;
        const auto keys = keysForLens(g.route);
        (void)clearCameraKeySettings(request_.get(), characteristics_, keys, resultKeys_, g.route.cameraId.c_str(),
                                     CameraKeySetting::Scope::Request);
        if (!resultKeys_.empty())
            (void)applyCameraKeySettings(request_.get(), characteristics_, resultKeys_, resultKeysCameraId_.c_str(),
                                         CameraKeySetting::Scope::Request, "lens", diag);
        (void)applyOpticalZoomCode(diag);  // resultKeys_ holds the zoom code it was activated with
        return true;
    }
    return false;
}

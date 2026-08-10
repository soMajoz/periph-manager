#[test]
fn android_usb_attach_reuses_one_long_lived_transport() {
    let manifest = std::fs::read_to_string(
        "android/app/src/main/AndroidManifest.xml",
    )
    .unwrap();
    let activity = std::fs::read_to_string(
        "android/app/src/main/java/com/periphmanager/android/MainActivity.kt",
    )
    .unwrap();

    assert!(manifest.contains("android:launchMode=\"singleTask\""));
    assert!(activity.contains("override fun onNewIntent(intent: Intent)"));
    assert!(activity.contains("usbTransport.discover()"));

    let on_destroy = activity
        .split("override fun onDestroy()")
        .nth(1)
        .unwrap()
        .split("private fun handleAction")
        .next()
        .unwrap();
    assert!(on_destroy.contains("usbTransport.stop()"));
    let on_stop = activity
        .split("override fun onStop()")
        .nth(1)
        .unwrap()
        .split("override fun onDestroy()")
        .next()
        .unwrap();
    assert!(on_stop.contains("BleConnectionMode.BLE"));
    assert!(on_stop.contains("bleTransport.stop()"));
    assert!(
        !on_stop.contains("usbTransport.stop()"),
        "foreground-only BLE must not tear down the long-lived USB serial session",
    );
}

#[test]
fn android_pm1_event_session_has_one_usb_reader() {
    let client = std::fs::read_to_string(
        "android/app/src/main/java/com/periphmanager/android/transport/Pm1Client.kt",
    )
    .unwrap();

    assert!(client.contains("private fun readSessionLineLocked()"));
    assert!(client.contains("requestLockedUntil(OP_EVENT_SUBSCRIBE)"));
    let event_session = client
        .split("fun startEventSession(")
        .nth(1)
        .unwrap()
        .split("fun resubscribeEvents")
        .next()
        .unwrap();
    assert!(
        event_session.find("streamSyncToken()").unwrap()
            < event_session.find("OP_EVENT_SUBSCRIBE").unwrap(),
        "the unique stream barrier must drain stale replies before event subscription",
    );
    assert!(client.contains("fun hotParams(): Map<String, String> = synchronized(commandLock)"));
    assert!(client.contains("private fun readTransferLocked("));
    assert!(client.contains("parameterCount(line) != null"));
    assert!(client.contains("resendOnIdle = true"));

    let hot_params = client
        .split("fun hotParams()")
        .nth(1)
        .unwrap()
        .split("fun setHotParam")
        .next()
        .unwrap();
    assert!(hot_params.contains("readSessionLineLocked()"));
    assert!(
        !hot_params.contains("readProtocolLine()"),
        "multi-line replies must be consumed by the long-lived reader queue",
    );

    let transfer = client
        .split("private fun readTransferLocked(")
        .nth(1)
        .unwrap()
        .split("private fun verifyCrc")
        .next()
        .unwrap();
    assert!(transfer.contains("readSessionLineLocked()"));
    assert!(!transfer.contains("readProtocolLine()"));
}

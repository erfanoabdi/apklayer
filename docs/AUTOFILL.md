# Autofill and Credential Manager

Password managers with an autofill service (KeePassDX, Bitwarden, Proton Pass) fill other apps' sign-in forms. Stage A (autofill) and stage B (Credential Manager, passkeys) work.

## Stage A: autofill (done)

```sh
apklayer settings set autofill-service <package>[/<service class>]   # a service for android.service.autofill.AutofillService behind BIND_AUTOFILL_SERVICE
apklayer settings unset autofill-service
```

One service per instance (as Android's one per user). Flow:

1. `HostAutofill` (app JVM, `HostTextBridge.followTextInput`): a text field with an autofill type takes focus. The app builds its window's
   `AssistStructure` (`new AssistStructure(activity, true, 0)`, what `ActivityThread.handleRequestAssistContextExtras` does) and sends it with the
   field's `AutofillId` to the hub (`HubProtocol.AUTOFILL_FILL`), off the main thread.
2. `HubAutofill` (hub): refuses a structure whose activity package is not the caller's registered package, binds the service, sends `onFillRequest`
   (`FillRequest` with one `FillContext`), unbinds when the answer is in.
3. The datasets go to a picker, a dialog of the hub's (`HubInstallDialog.choose`, a window of the shell's, as the permission prompts): the app can
   neither read nor click it. Rows are the text of each dataset's presentation `RemoteViews` (`setText` actions); the heading names the app and the
   service, the body the app's registered package.
4. The chosen dataset's `{AutofillId, AutofillValue}` pairs return to the app, which applies them with `View.autofill` on the main thread.

`AutofillManager.isEnabled()`, `isAutofillSupported()` and `getAutofillServiceComponentName()` follow the setting (`HostAutofill.configure`, the
Robolectric `ShadowAutofillManager`).

Test: group `autofill` (`tests/vm/autofill.py`; apps `hello-autofill-app` and `hello-autofill-service`): the form's username field asks, the test clicks
"bob" and "Fill" in the hub's picker, the form holds bob/hunter2 (also in `apklayer ui dump`); without a service, `isEnabled()` is false and nothing is asked.

### Also done in stage A
Authentication (`FillResponse`/`Dataset` authentication through `HubPendingIntents`), `SaveRequest` with the hub's save dialog, the session protocol (commit, finish, `requestAutofill`), 400-field structures, the Manager's Settings cards (`apklayer services autofill|credential`). Group `autofill`: 13 checks. Group `autofill-keepassdx` (needs the APK and a test database) runs KeePassDX locked: its service puts the `AssistStructure` it read into the unlock PendingIntent's intent, the transfer binder lives in the service's headless host, and the window process of the unlock activity replaces that host, so the hub ends the host only after the pending unlock answered (`HubAutofill.awaitAuthentications`).

### Open (parked)
- Picker rows are the datasets' text, not their `RemoteViews` layout (no icons).

## Stage B: Credential Manager and passkeys (done)

```sh
apklayer settings set credential-provider <package>[/<class>]
```

`HubCredentials` serves `credential` (`ICredentialManager`) only while a provider is chosen (`HostConfiguration.credentialProvider()`): without one `getSystemService(CredentialManager.class)` stays as before. Get and create call the provider's `onBeginGetCredential` / `onBeginCreateCredential` with a `CallingAppInfo` whose package is the caller's registered one and whose signers come from the installed APK (the hub sets them through `ShadowSigningInfo`). Entries are listed in the hub's picker; the chosen entry's `PendingIntent` runs through `HubPendingIntents`, and its `GetCredentialResponse` / `CreateCredentialResponse` goes back to the app. Not done: origin of privileged browsers, `clearCredentialState` beyond success, prepare-get.

Tests: group `credentials` (`hello-credentials-app`, `hello-credentials-provider`): password create and get, CallingAppInfo certificate, passkey create then sign and verify, canceled picker (USER_CANCELED), no provider. Group `credentials-keepassdx`: KeePassDX locked, unlocked in its own screen, the app gets the entry.

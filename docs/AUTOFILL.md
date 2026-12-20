# Autofill and Credential Manager

Password managers with an autofill service (KeePassDX, Bitwarden, Proton Pass) fill other apps' sign-in forms. Stage A (autofill) works; stage B
(Credential Manager, passkeys) is planned below and not started.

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

### Not done (stage A)
- `AutofillManager`'s own session protocol (`IAutoFillManager`, `notifyValueChanged`, `requestAutofill`, `commit`/`cancel`, fill-event history): the app asks on focus only, once per focus change.
- `SaveRequest` (new or changed credentials are not offered to the service), inline suggestions, fill dialogs.
- Authentication: a response or dataset that needs the service's unlock activity (`FillResponse.getAuthentication`, `Dataset.getAuthentication`: KeePassDX with a locked database) is dropped. Plan: start the `IntentSender` in the service's app with `HubPendingIntents` (`PI_SEND_FOR_RESULT`), read `EXTRA_AUTHENTICATION_RESULT` as the new `FillResponse`/`Dataset`.
- The picker shows text only, not the service's `RemoteViews` layout (no icons).
- The manager's Settings page does not list the services yet; the CLI setting is the only way to choose one.
- Web fields of a WebView: only what the WebView's own autofill structure provides; not tested.
- KeePassDX, Bitwarden and Proton Pass were not run (not in the local corpus; no downloads were made).

## Stage B: Credential Manager and passkeys (plan, not started)

Goal: `CredentialManager.getCredential` / `createCredential` (and androidx.credentials, which calls the platform one on API 34+) reach the credential providers
the person enabled, with the same picker outside the app, and the provider learns the real caller.

1. **Service.** Register `credential` (`android.credentials.ICredentialManager`) as a hub-served system service (the pattern of `HubAccounts`/`HubNfc`: `RealBinder`
   lookup from `ShadowHostServiceManager.hub`). The app-side `CredentialManager` is the framework's; `isEnabledCredentialProviderService`, `registerCredentialDescription`
   and `setEnabledProviders` can be thin first.
2. **Providers.** Installed services for `android.service.credentials.CredentialProviderService` behind `BIND_CREDENTIAL_PROVIDER_SERVICE`; the enabled set is a setting beside
   `autofill-service` (`apklayer settings set credential-providers pkg[,pkg]`; the manager lists them). Bind each with `HubServiceBindings` as `HubAutofill` does.
3. **Get.** `ICredentialManager.executeGetCredential(GetCredentialRequest, callback, callingPackage)`: the hub builds a `BeginGetCredentialRequest` for each provider with
   `CallingAppInfo(package, SigningInfo, origin)` and calls `onBeginGetCredential`. The `BeginGetCredentialResponse` carries entries (`CredentialEntry`, `Action`, `AuthenticationAction`),
   each with a `PendingIntent` into the provider's own UI.
4. **Picker.** The entries in `HubInstallDialog.choose` (as stage A's, heading names the app and the verified package). The chosen entry's `PendingIntent` is sent through
   `HubPendingIntents` with the provider's `ProviderPendingIntentResponse` extras (`android.service.credentials.extra.GET_CREDENTIAL_REQUEST`); the provider's activity
   (unlock, user verification) ends with `PendingIntentHelper.setGetCredentialResponse`; the hub returns it to the app's `GetCredentialCallback`.
5. **Create.** The same with `BeginCreateCredentialRequest`, `onBeginCreateCredential`, `CreateEntry` and `PendingIntent`s (passkey registration, password save).
6. **Verified caller.** `CallingAppInfo` comes from the hub's `HubPackages` (the caller's registered package and the signing certificate of its installed APK), never from the
   request. Privileged browsers' `origin` needs the provider's allow list (`CredentialManager` privileged apps); first version: none.
7. **Passkey data.** `CreatePublicKeyCredentialRequest`/`GetPublicKeyCredentialOption` JSON is the provider's to parse; the hub only passes the `Bundle`s.
8. **Test.** Extend `hello-autofill-service` into a provider with one password and one passkey entry (a fixed key pair, `android.security.keystore`), and a client app
   calling `androidx.credentials`; group `credentials`, answers by test input as `tests/vm/autofill.py`.

Not in the first version: autofill-through-credential-manager (`FillResponse.FLAG_CREDENTIAL_MANAGER_RESPONSE`), biometric prompts in the picker, Digital Credentials / wallet.

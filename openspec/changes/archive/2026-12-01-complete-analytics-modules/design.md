# Design

## Context

`SceneDescriptionHandler` serves the two module inventory reads and `GetSupportedMetadata`. Analytics and the Media serializers currently assemble module lists from the legacy `analyticsModules` array and the built-in scene catalog. `AnalyticsRules` has the snapshot used by the event worker, while the profile manager's catalog backs SOAP reads and can save to either legacy `media_profiles.config` or native `channels.config`. See [proposal.md](proposal.md) and the [spec delta](specs/nvr-channel-analytics/spec.md).

## Goals / Non-Goals

**Goals**

- Use the existing scene-module identities and build a common definition for descriptions, options, validation, defaults and serialization.
- Persist parameter edits through both catalog modes and publish the resulting values with configuration-scoped live scenes.

**Non-Goals**

- New module types, dynamic instance provisioning, and changes to the analytics rule interface.

## Decisions

1. **Bind the SOAP handlers to the existing ONVIF 24.12 contract.** Use Analytics §6.1 and §§6.3–6.4 and the pinned Analytics WSDL 20.12, its imports (`onvif.xsd`, `common.xsd`, `metadatastream.xsd` and transitive schemas), and the matching Media and Media2 WSDLs. Register options with READ_MEDIA and mutations with ACTUATE. The service namespace and SOAP action base are `http://www.onvif.org/ver20/analytics/wsdl`. Parse the optional `tan:Type` before the required `tan:ConfigurationToken`, and resolve its QName where the value is declared. Apply the same expanded-name check to `tt:Config/@Type`. Return repeatable `tan:Options` carrying `Name`, `AnalyticsModule`, and the option value element. The mutation requests put the token first, followed by one or more `tan:AnalyticsModule` entries for create/modify or `tan:AnalyticsModuleName` entries for delete. Use SOAP 1.2 content and the operation-specific fault hierarchy, including Sender/Action/FixedModules and Receiver/Action/TypeChangeProhibited. Reuse shared envelope and HTTP helpers. [Analytics Service 24.12](https://www.onvif.org/specs/2412/ONVIF-Analytics-Service-Spec-v2412.pdf) · [Pinned WSDL/XSD release](https://github.com/onvif/specs/tree/d7f3684501c4a6d58f879e72e1e3322c120f95e6)
2. **Make the built-in ObjectTracker configurable.** Describe `ClassificationLikelihood` as `xs:float`, advertise its `tt:FloatRange` [0, 1], and default it to 1. Describe `IncludeBodyDescriptor` as `xs:boolean` with no options entry and default it to true. The defaults preserve the current live output. Return both values under `tt:Parameters` in configured module reads. Keep the existing instance names and vendor QNames. Describe the tracker as fixed with `maxInstances=1` to expose its single-instance limit. Continue using the tracker sample for `GetSupportedMetadata` as a type-level example of the module's output. A response containing zero options is appropriate for LPR and Face Recognition, which have no configurable module parameters.
3. **Use a single transaction for persisted edits.** Add optional typed settings for the fixed tracker to each analytics configuration and default missing settings on read. Preserve `supportedSceneModules`, `sceneModules`, and the legacy `analyticsModules` representation. Resolve installed instance names against the addressed configuration. Validate all items and parameter types, reject duplicate entries, and stage changes on a candidate before saving through the profile manager. Hold the existing catalog lock for the transaction and synchronize committed tracker settings to the runtime snapshot under its mutex. Publish runtime state only after the save succeeds. Reuse the save and rollback pattern for rules while keeping edits to their own configuration fields. Keep the runtime worker independent of the catalog, and ensure the two locks follow the existing catalog-to-analytics acquisition order.
4. **Apply settings at frame publication.** The scene buffer tracks objects and allocates IDs by source, then creates a frame for each analytics configuration. Apply the committed settings to each tracker frame when it is produced. Set the classification likelihood and omit the body descriptor when disabled without mutating shared tracked objects. Preserve object IDs, geometry, event behavior, and the sample metadata contract.
5. **Publish capabilities together with behavior.** Update Analytics `GetServiceCapabilities` and Device `GetServices` with capability inclusion, plus the legacy module support field in `GetCapabilities` where defined. Use the same values for these views. Fixed types preserve the existing deployment topology. Return the specified faults for create/delete on fixed modules and use the applicable invalid type/name faults for unknown entries.

## Risks / Trade-offs

- SOAP clients may declare the same prefix at different levels. Cover inherited bindings, local rebinding, foreign namespaces, and unprefixed requests with a default element namespace.
- A successful save updates the catalog and the runtime snapshot. Serialize writes and test save failures in both storage modes, including changes to unrelated rules or profiles around module edits.
- The current sandbox denied DNS access for the immutable WSDL URL. The Analytics Service 24.12 specification was reviewed and the operation shapes were cross-checked in a locally available Analytics WSDL 20.12 from a different checkout. Confirm the pinned files and their imports before implementation and use that set for schema verification.

## Migration Plan

Existing configurations read with the current defaults and gain an optional settings field on mutation. Update the JSON schemas and document how to restore a pre-update configuration copy when rolling back to a binary with the older schema. Use disposable configuration copies when verifying persistence and rollback.

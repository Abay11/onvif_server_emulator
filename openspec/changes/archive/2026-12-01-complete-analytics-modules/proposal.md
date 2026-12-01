# Proposal

## Why

ONVIF clients need to discover which analytics module settings are available for each configuration, update installed modules, and read back the current settings through Analytics, Media, and Media2.

## What Changes

- Implement configuration-scoped `GetAnalyticsModuleOptions` and `ModifyAnalyticsModules`. Give the installed ObjectTracker module a parameter with advertised options and a parameter without options.
- Expose consistent module descriptions, options and persisted values through Analytics and the Media/Media2 analytics configuration views. Apply tracker parameters to live synthetic scene metadata for the addressed configuration.
- Return the applicable SOAP fault when clients try to create or remove a fixed module.
- Advertise module and options support consistently through Analytics and Device.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-channel-analytics` gains module option discovery and validated parameter updates per analytics configuration, with fixed-module lifecycle handling and consistent readback.

## Impact

Analytics SOAP dispatch and capability responses, Media and Media2 analytics configuration serialization, analytics state and persistence for both configuration formats, and ObjectTracker scene publication. The protocol baseline follows the repository's [ONVIF Analytics Service 24.12](https://www.onvif.org/specs/2412/ONVIF-Analytics-Service-Spec-v2412.pdf) and [pinned 24.12 WSDL/XSD release](https://github.com/onvif/specs/tree/d7f3684501c4a6d58f879e72e1e3322c120f95e6).

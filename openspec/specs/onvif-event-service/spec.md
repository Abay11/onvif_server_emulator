# onvif-event-service Specification

## Purpose

Let ONVIF clients discover the emulator's event capabilities and receive filtered notifications through PullPoint or the optional Basic Notification interface.

## Requirements

### Requirement: Discover consistent Event service capabilities

The Event service SHALL expose `GetServiceCapabilities` as `PRE_AUTH`. Device `GetServices` SHALL use the same Events capability values when `IncludeCapability=true`. The service SHALL advertise a positive `MaxPullPoints` and disclose its actual support for optional features.

#### Scenario: Compare standalone and embedded capabilities

- **WHEN** a client invokes Events `GetServiceCapabilities` and Device `GetServices` with capabilities enabled
- **THEN** each response contains an Events-namespace `Capabilities` element with the same attributes and values
- **AND** both responses have SOAP 1.2 content type

#### Scenario: Omit capability details on request

- **WHEN** a client calls Device `GetServices` with `IncludeCapability=false`
- **THEN** the Events entry lists its namespace, address and version with no capabilities element

#### Scenario: Reach the advertised PullPoint capacity

- **WHEN** clients create the advertised number of simultaneous PullPoints and request one more
- **THEN** the first subscriptions have unique usable endpoints and the excess request receives `wsnt:SubscribeCreationFailedFault`
- **AND** expiry or explicit unsubscribe releases capacity for another subscription

### Requirement: Honor subscription termination times

The service SHALL accept positive relative durations and future absolute UTC deadlines for `InitialTerminationTime` and `Renew.TerminationTime` within the supported range. It SHALL return UTC times with the `Z` suffix and expire subscriptions at their reported deadlines unless renewed. A valid PullMessages request SHALL keep its active PullPoint alive through the wait and for at least the request's Timeout after the response.

#### Scenario: Expire a short subscription

- **WHEN** a client creates a PullPoint with `PT20S` or the equivalent future UTC deadline and leaves it idle
- **THEN** the response reports the accepted deadline and operations after it receive `wsrf-r:ResourceUnknownFault`

#### Scenario: Renew the subscription and replace its deadline

- **WHEN** a client renews an active subscription with a valid new deadline
- **THEN** the response reports that deadline and the subscription follows it

#### Scenario: Reject invalid termination times

- **WHEN** a client requests a malformed, expired or unsupported termination time
- **THEN** the service returns the applicable typed creation or renewal fault
- **AND** a rejected request leaves subscription allocation and existing deadlines unchanged

### Requirement: Return typed Event subscription faults

For WS-BaseNotification subscription faults, including removed or expired subscription references, the server SHALL return a SOAP 1.2 fault with the ONVIF WS-Addressing fault action, HTTP 500 and SOAP content type. Where defined, the fault SHALL carry the applicable typed detail.

#### Scenario: Unsubscribe twice

- **WHEN** a client repeats Unsubscribe on the same endpoint after a successful Unsubscribe
- **THEN** the response contains the `wsrf-r:ResourceUnknownFault` detail and the action `http://www.w3.org/2005/08/addressing/soap/fault`

#### Scenario: Close a waiting PullMessages request

- **WHEN** a subscription with an outstanding PullMessages request closes
- **THEN** the pending request completes once with the typed resource fault

### Requirement: Filter notifications by topic and message content

The Event service SHALL advertise the supported Concrete, ConcreteSet and ItemFilter dialects in generated and file-backed event properties. A subscription SHALL apply all supplied filter elements to initial state, live events and supported synchronization snapshots before events count against queue or delivery limits.

#### Scenario: Use advertised topics to select events

- **WHEN** a client selects topics returned by `GetEventProperties` using an exact expression, alternatives or a subtree and binds its own prefixes to the required namespaces
- **THEN** the subscription delivers precisely the events selected by the expression
- **AND** synchronization delivers current state for matching property topics

#### Scenario: Combine a topic with ItemFilter

- **WHEN** a client subscribes with a valid topic expression and an ItemFilter over item names or values
- **THEN** delivery includes only notifications matching both expressions
- **AND** ItemFilter applies Core section 9.4.4 semantics across Source, Key and Data, including item kind, namespace, boolean operators and precedence

#### Scenario: Reject malformed filters

- **WHEN** a client supplies an empty TopicExpression, a bare alternative operator, a malformed ItemFilter, an unsupported dialect or an unknown filter element
- **THEN** the service returns the applicable subscription fault and allocates no subscription

### Requirement: Deliver Basic Notification when enabled

When enabled, the NotificationProducer SHALL accept authorized `Subscribe` requests and send matching `wsnt:Notify` messages to supported HTTP(S) consumer endpoints. Its subscription endpoints SHALL support `Renew`, `Unsubscribe` and `SetSynchronizationPoint`. When disabled, the Event service SHALL advertise zero notification producers and reject `Subscribe` with a SOAP fault.

#### Scenario: Deliver and terminate a callback subscription

- **WHEN** a client subscribes with a valid ConsumerReference and a filter that matches a generated event
- **THEN** the server returns a unique subscription reference and posts a valid Notify message containing the matching event
- **AND** subsequent events cease to be scheduled for that endpoint after unsubscribe or expiry

#### Scenario: Accept equivalent XML namespace bindings

- **WHEN** a client sends equivalent Subscribe or subscription-manager operations using default namespaces, alternate prefixes, multiple prefixes for one URI or a locally rebound prefix
- **THEN** the service resolves the operation, addressing headers and parameters by namespace URI and local name

#### Scenario: Reject an unsupported consumer address

- **WHEN** an authorized client supplies a malformed or disallowed callback address
- **THEN** the service returns a SOAP fault and allocates no subscription

'use strict';

// Build-host only. These reviewed AppState private members are intentionally
// append-only within each family: their fixed names must not depend on build
// order, profile inclusion, or Terser's frequency-based name selection.
// Do not add wildcard patterns. Public methods, DOM metadata, wire keys,
// quoted/reflected names and cross-family consumers are excluded.
const fs = require('node:fs');
const path = require('node:path');
const {parse} = require('acorn');
const {minify_sync} = require('terser');
const ROOT = path.resolve(__dirname, '..');
const FAMILY_FILES = Object.freeze({
    execution: Object.freeze(['periph-exec.js', 'periph-exec-form.js', 'periph-exec-sensor.js',
        'periph-exec-templates.js', 'periph-exec-modbus.js', 'periph-exec-effects.js']),
    peripherals: Object.freeze(['peripherals.js', 'peripheral-io.js', 'peripheral-save.js']),
    ota: Object.freeze(['device-ota.js']),
    transfer: Object.freeze(['device-config-transfer.js']),
    fullscreen: Object.freeze(['dashboard-fullscreen.js']),
    ir: Object.freeze(['ir-remote.js']),
    rf: Object.freeze(['rf-remote.js']),
    config: Object.freeze(['device-config.js']),
    network: Object.freeze(['network.js'])
});
const PRIVATE_NAMES = Object.freeze({
    execution: Object.freeze([
        '_bindPeriphExecModalEvents',
        '_buildPeriphExecEffectsDisplayPanel',
        '_buildPeriphExecFormWarnings',
        '_buildPeriphExecInlineActionPanel',
        '_buildPeriphExecModbusPanel',
        '_buildPeriphExecTemplateDraft',
        '_clearAllFieldErrors',
        '_clearPeriphExecEventCatalogCache',
        '_clearPeriphExecRiskNotice',
        '_collectPeriphExecActions',
        '_collectPeriphExecEffectsAction',
        '_collectPeriphExecSensorAction',
        '_collectPeriphExecTriggers',
        '_collectSdRecorderConfig',
        '_collectThermostatConfig',
        '_createPeriphExecActionElement',
        '_createPeriphExecTriggerElement',
        '_ensurePeriphExecEditor',
        '_ensurePeriphExecModbusHealth',
        '_extractDataSources',
        '_findPeriphExecRemoteChannel',
        '_formatOledCounterStats',
        '_formatPeriphExecAge',
        '_formatPeriphExecCapacitySummary',
        '_formatPeriphExecPercent',
        '_formatPeriphExecUptimeMs',
        '_getConfiguredSensorDetails',
        '_getModbusDeviceByPeriphId',
        '_getPeriphExecActionSummary',
        '_getPeriphExecBlock',
        '_getPeriphExecBlockIndex',
        '_getPeriphExecBlockLimit',
        '_getPeriphExecCachedHealth',
        '_getPeriphExecDynamicEvents',
        '_getPeriphExecEventCatalog',
        '_getPeriphExecEventCategories',
        '_getPeriphExecLazyActionModule',
        '_getPeriphExecLocalSensorSources',
        '_getPeriphExecPageGeneration',
        '_getPeriphExecRiskMeta',
        '_getPeriphExecSensorPanelState',
        '_getPeriphExecStaticEvents',
        '_getPeriphExecTemplateTarget',
        '_getPeriphExecTriggerSummary',
        '_handlePeriphExecActionChange',
        '_handlePeriphExecActionClick',
        '_handlePeriphExecTriggerChange',
        '_handlePeriphExecTriggerClick',
        '_handlePeriphExecTriggerInput',
        '_hasSetModeTrigger',
        '_hiddenClass',
        '_highlightFieldError',
        '_initNeoPixelPresetFromData',
        '_invalidatePeriphExecRuntimeCaches',
        '_invalidatePeriphExecTemplatePreview',
        '_isNeoPixelTarget',
        '_isPeriphExecCapacityFull',
        '_isPeriphExecEditLoadActive',
        '_isPeriphExecEditRetryable',
        '_isPeriphExecEditorReady',
        '_isPollTriggerActive',
        '_isRfModuleTarget',
        '_isSetPwmTarget',
        '_loadPeriphExecEditData',
        '_loadPeriphExecLazyActionModule',
        '_loadPeriphExecRemoteChoices',
        '_makePeriphExecCollectionDraft',
        '_mountPeriphExecLazyActionPanel',
        '_onCtrlDeviceToggle',
        '_onNeoPixelPresetChange',
        '_onPeriphChannelSelect',
        '_onPeriphDeviceSelect',
        '_onTargetPeriphChange',
        '_pca9685CommandCatalog',
        '_pca9685CommandError',
        '_peConfiguredSensorError',
        '_peCurrentPage',
        '_peDataSources',
        '_peEditLoadSeq',
        '_peEditorDataReady',
        '_peExecRules',
        '_peLazyModuleError',
        '_peListFilter',
        '_peListSequence',
        '_peManualRuns',
        '_peModbusHealth',
        '_peModbusHealthFetchedAt',
        '_peModbusHealthPromise',
        '_pePageSize',
        '_pePeripherals',
        '_pePreflightReview',
        '_peProfile',
        '_peRemoteChannels',
        '_peRemoteResourcesAvailable',
        '_peSavePending',
        '_peSdRecorder',
        '_peSensorExtraJsonError',
        '_peSensorSources',
        '_peTemplateModbusConfig',
        '_peTemplatePreview',
        '_peThermostats',
        '_peTotalRules',
        '_peTypeCatalog',
        '_peWeatherSources',
        '_periphExecContractNotes',
        '_periphExecFormFingerprint',
        '_periphExecTemplateIdentity',
        '_populateButtonPeriphSelect',
        '_populateEventCategoriesInBlock',
        '_populateEventSelectInBlock',
        '_populateIrKeySelect',
        '_populateModbusDevicePanel',
        '_populatePeriphExecFilter',
        '_populatePeriphSelect',
        '_populateRemoteResourceSelect',
        '_populateRfKeySelect',
        '_populateRtcTargetSelect',
        '_populateSdTargetSelect',
        '_populateSensorPeriphSelect',
        '_populateThermostatTargetSelect',
        '_populateTriggerPeriphSelect',
        '_preflightPeriphExecSave',
        '_readPeriphExecTemplateInput',
        '_rebuildActionBlocksForTriggerChange',
        '_refreshPeriphExecList',
        '_refreshPeriphExecResults',
        '_refreshPeriphExecRiskNotice',
        '_refreshPeriphExecTemplateChoices',
        '_reindexPeriphExecBlocks',

        '_renderPeriphExecActionButton',
        '_renderPeriphExecLazyActionPanel',
        '_renderPeriphExecPagination',
        '_renderPeriphExecResults',
        '_renderPeriphExecRuleActions',
        '_renderPeriphExecRuleRow',
        '_renderPeriphExecStatusBadge',
        '_renderRtcCommandOptions',
        '_renderRtcSetOptions',
        '_renderSdRecorderRuntime',
        '_renderSensorDataFieldOptions',
        '_renderThermostatRuntime',

        '_requirePeriphExecData',
        '_resetPeriphExecTemplateWizard',
        '_resolvePeriphExecRiskLevel',
        '_restorePeriphExecLazyPanel',
        '_sdRecorderConfigSchema',
        '_setPeriphExecCapacity',
        '_setSectionVisible',
        '_setupSdRecorderRuleForm',
        '_setupThermostatRuleForm',
        '_showModbusCtrlPanel',
        '_showModbusTriggerCtrlPanel',
        '_snapshotPeriphExecLazyPanel',
        '_storePeriphExecTypeCatalog',
        '_syncConfiguredSensorAction',
        '_syncDhtSensorField',
        '_syncModbusActionOptions',
        '_syncPca9685ActionFields',
        '_syncRemoteActionValueState',
        '_syncSetModeToActions',
        '_thermostatConfigSchema',
        '_thermostatSources',
        '_thermostatTargets',
        '_uartSendHelp',
        '_updateExpanderActionAvailability',
        '_updateModbusWriteHelp',
        '_updateNeoPixelPresetVisibility',
        '_updatePeriphExecAddButtons',
        '_updatePeriphExecPanelOptions',
        '_validateSdRecorderForm',
        '_validateThermostatForm'
    ]),
    peripherals: Object.freeze([
        '_appendPeripheralIoLog',
        '_applyAnalogSignalDefaults',
        '_applyH1ConfigInput',
        '_bindPeripheralIoModalEvents',
        '_bindPeripheralModalEvents',
        '_canOpenPeripheralDiagnostics',
        '_clearPeripheralDs1302Reading',
        '_collectI2cDriverConfig',
        '_collectPca9685Config',
        '_descriptorPinRoles',
        '_descriptorStringList',
        '_diagnosticButtonLabel',
        '_diagnosticButtonTitle',
        '_ensurePeripheralIoModal',
        '_fallbackPinRoles',
        '_fillDriverSelect',
        '_formatI2cAddress',
        '_formatPeripheralBytes',
        '_formatPeripheralCapacitySummary',
        '_getPeripheralDiagnosticBlockReason',
        '_getPeripheralDiagnosticKind',
        '_getPeripheralDriverDescriptors',
        '_getPeripheralDriverMeta',
        '_getPeripheralTypeDescriptor',
        '_getPeripheralUartPayloadInfo',
        '_getPinRecommendation',
        '_h1FieldError',
        '_handlePeripheralTableClick',
        '_initPeripheralRemotePanel',
        '_isPeripheralTypeAvailable',
        '_isUnsupportedPeripheralPreflight',
        '_loadPeripheralHardwareCapabilities',
        '_loadPeripheralProviders',
        '_loadPeripheralSaveModule',
        '_normalizePeripheralHex',
        '_normalizePeripheralPreflight',
        '_openPeripheralIoWorkspace',
        '_openPeripheralResources',
        '_pausePeripheralUartPolling',
        '_pendingSensorDriverParams',
        '_periphCurrentPage',
        '_periphFormConfig',
        '_periphFormSession',
        '_periphHardware',
        '_periphI2cOperation',
        '_periphIoBlocked',
        '_periphIoBusy',
        '_periphIoConfig',
        '_periphIoId',
        '_periphIoKind',
        '_periphIoModalBound',
        '_periphIoPollTimer',
        '_periphIoSession',
        '_periphIoType',
        '_periphListFilter',
        '_periphListSequence',
        '_periphPageSize',
        '_periphPcaReview',
        '_periphPcaStatus',
        '_periphPreflightAcknowledgements',
        '_periphPreflightFingerprint',
        '_periphProfile',
        '_periphProviders',
        '_periphResourceDialog',
        '_periphResourceOpen',
        '_periphResourceRequest',
        '_periphSaveBusy',
        '_periphToggleBusy',
        '_periphTotalCount',
        '_periphTypeCatalog',
        '_periphTypeCatalogLoading',
        '_periphUartHexLog',
        '_periphUartTextLog',
        '_peripheralConfigFingerprint',
        '_peripheralIoErrorMessage',
        '_peripheralResourcesText',
        '_populatePeripheralDiagnosticChannels',
        '_refreshPeripheralList',
        '_renderDriverParams',
        '_renderPeriphPagination',
        '_renderPeripheralActionButton',
        '_renderPeripheralDs1302Data',
        '_renderPeripheralI2cData',
        '_renderPeripheralIoReading',
        '_renderPeripheralLcd1602Data',
        '_renderPeripheralPca9685',
        '_renderPeripheralPreflight',
        '_renderPeripheralRfidData',
        '_renderPeripheralSdData',
        '_resetPeripheralPreflight',
        '_runPeripheralPreflight',
        '_savePeripheralConfigWithModule',
        '_schedulePeripheralIoPolling',
        '_selectMcpGroupChannels',
        '_selectMcpGroupChannelsLoaded',
        '_setFeatureAvailabilityHint',
        '_setPeripheralCapacity',
        '_setPeripheralIoBusy',
        '_setPeripheralIoError',
        '_setPeripheralIoOutput',
        '_setPeripheralIoText',
        '_setPeripheralReferenceOptions',
        '_showPeripheralRemoteManagement',
        '_stopPeripheralIoPolling',
        '_syncPeripheralTypeSelect',
        '_updateDisplayFields',
        '_updateGenericSensorDriverFields',
        '_updateGpioSourceFields',
        '_updateIoExpanderFields',
        '_updatePca9685Controls',
        '_updatePca9685Fields',
        '_updatePeripheralPinRoleHint',
        '_updatePeripheralTypeAvailability',
        '_updateSdContentCount',
        '_updateSdcardPinHints',
        '_validatePinsInline',
        '_restoreRtcBootSeed',
        '_displaySpiMin', '_xptCalibration', '_refreshAdsScanFields'
    ]),
    // Fixed names shared by all lazy chunks in the same directory. Keep
    // reflected dispatch keys, browser hooks and wire fields out of these lists.
    protocol: Object.freeze(`
        _applyProtocolMotorState _bindMqttBinaryOtaTopicGuard _buildMasterDataCard
        _buildModbusInstrumentDraft _buildMqttTopicItemHtml _clearMqttDeferredTestTimer
        _collectMqttPublishTopics _collectMqttSubscribeTopics _collectMqttTopics _confirmMotorTravel
        _createMqttPublishTopicElement _createMqttSubscribeTopicElement _createMqttTopicElement
        _ctrlModalCommandsBlocked _deleteDevice _devicePidCache _devicePwmCache _editDevice
        _editingDeviceIdx _editingTaskIdx _formatMasterAge _formatMasterPercent
        _formatMqttReportQueueStatus _formatMqttReportRetirementStatus _getCoilParams _getMasterRiskMeta
        _getMasterTaskStatusMeta _getModbusControlRefreshInterval _getMotorDevParams
        _getMqttDeferredPollIntervalMs _getMqttPublishTopicOptions _getMqttStatusFailureReason
        _getMqttSubscribeTopicOptions _getPidParams _getProtocolBadgeTone _getProtocolControlDeviceInfo
        _getProtocolIndexedItem _getProtocolSaveEndpoint _getPwmParams _handleCoilGridClick
        _handleMappingTableClick _handleMqttApiFail _handlePidGridClick _handleProtocolActionClick
        _handlePublishTopicClick _handlePwmGridChange _handlePwmGridInput _handleSubscribeTopicClick
        _hasProtocolConfigSection _isModbusControlDevice _loadFullProtocolConfig _loadModbusDevices
        _loadMqttPublishTopics _loadMqttSubscribeTopics _loadUartPeripherals _masterStatusTimer
        _mbInstrumentNonce _mbInstrumentReview _modbusControlLoadTimer _modbusControlModuleLoading
        _modbusControlPendingButton _modbusControlPendingIndex _modbusCtrlGeneration _modbusCtrlOffline
        _modbusEditSavePending _modbusInstrumentInputs _modbusRtuLoaded _modbusStatusSSEHandler
        _motorRequestError _motorTravelDraftSupported _motorUnknownRunState _mqttAutoReconnPollTimer
        _mqttAutoReconnectTriggered _mqttConnectingStartTime _mqttDeferredTestTimer _mqttErrorCodeToText
        _mqttLitePollCount _mqttLitePollStopped _mqttLitePollTimer _mqttPollInterval _mqttRetryTimer
        _mqttStatusRequestSeq _mqttStatusTimer _mqttStatusRequest _mqttTlsSupported
        _mqttTopicTypeOptions _onPidInputChange _onPwmNumChange _onPwmSliderChange _onPwmSliderInput
        _openCtrlModal _openEditModal _openTaskEditModal _pidAutoRefreshErrors _pidAutoRefreshTimer
        _pidValues _protocolFragmentMap _protocolLiteConfig _protocolMotorAcknowledged
        _protocolMotorHasDraft _protocolMotorPending _protocolMotorRequest _protocolMotorSequence
        _protocolMotorSyncTimer _protocolMotorTravel _protocolMotorViewCurrent _pwmStates
        _reindexMqttTopicItems _removeDevice _renderAllDeviceControlRow _renderAllDeviceSensorRow
        _renderAllDevices _renderDeviceTable _renderModbusDeviceRow _renderMqttQosOptions _renderPidGrid
        _renderProtocolActionButton _renderProtocolActionCell _renderProtocolBadge _renderProtocolEmptyRow
        _renderProtocolStatus _renderPwmGrid _scheduleCoilAutoRefresh _scheduleMqttDeferredStatusPoll
        _schedulePidAutoRefresh _setMqttFailureStatus _setMqttPendingStatus _setMqttStatusReason
        _setProtocolActionLoading _setProtocolFragmentError _startMqttStatusPolling _startProtocolMotorSync
        _stopCoilAutoRefresh _stopPidAutoRefreshOnErrors _syncMqttBinaryOtaTopicState _uartPeripherals
        _updateDelayChannelSelect _updateModbusStatusUI _updateMqttReportQueueUI
        _beginMqttRefresh _finishMqttRefresh _mqttFeedback _mqttTest _mqttSave _mqttStatus _mqttLoad _mqttStatusRead
        _protocolLoad _renderMasterHealth _masterLastGood _masterStatusRequest _masterPolls
        _clearMasterSnapshot _renderMasterDataGrid
    `.trim().split(/\s+/)),
    control: Object.freeze(`
        _DC_DEVICE_ICON_SVG _DC_POWER_ICON_SVG _buildMonitorGroupsFromModbus _dcAutoGridLayout
        _dcBatchPending _dcBatchPwm _dcBindLayoutDocumentEvents _dcCancelCoilRetry
        _dcCancelLayoutInteraction _dcCancelPendingDelays _dcClearRuntimeState _dcCoilReads
        _dcCoilRetryDelays _dcControlRules _dcEventAbort _dcEventsTarget _dcFullscreenEventsBound
        _dcGetCoilParams _dcGetMotorParams _dcGetPidParams _dcGetPwmParams _dcGetZoom
        _dcGroupExecutionRules _dcInitCancelled _dcKeyboardEventsBound _dcLastModbusEventAt
        _dcLastSensorEventAt _dcLayoutDocumentEventsBound _dcMarkSnapshotStale _dcModbusInitGeneration
        _dcModbusInitRunning _dcMonitorPresentation _dcMotorAcknowledgements _dcMotorAction _dcMotorPending
        _dcMotorRequest _dcMotorSequence _dcMotorSet _dcMotorSyncToken _dcOnPwmSliderInput _dcRecoveryDelay
        _dcRefreshMotorStatus _dcRefreshPidStatus _dcRefreshPwmStatus _dcRelayRequestGeneration
        _dcRerenderCoilGrid _dcRerenderPidGrid _dcRerenderPwmGrid _dcRuntimeLoadPromise _dcSampleNow
        _dcSampleRemaining _dcSaveLayout _dcScheduleSnapshotRecovery _dcSetPidParam _dcSetPwmChannel
        _dcSetRuleBusy _dcSetZoom _dcStartMotorSync _dcTrendId _dcTrendSources _dcUpdateFullscreenBtn
        _dcUpdateMotorRunUI _dcUpdateMotorUIFromSSE _dcZoomIn _dcZoomLevel _dcZoomOut _dcZoomReset
        _deviceName _formatDcAge _formatDcModbusWarning _formatDcPercent _formatDcScaledValue
        _getDcPidCards _getDcRiskMeta _getMonitorIcon _getMonitorToneClass _getMonitorUnit
        _isDeviceControlFeatureActive _isDeviceControlRuntimeReady _parseSensorId _renderControlButton
        _renderControlGroup _renderControlSection _renderDcActionBar _renderDcActionButton
        _renderDcCardHeader _renderDcCoilCard _renderDcMotorPanel _renderDcMotorParamsSection
        _renderDcMotorStatusCard _renderDcPidCard _renderDcPidGrid _renderDcPidPanel _renderDcPwmGrid
        _renderDcPwmPanel _renderDcPwmRow _renderDcRelayDelaySection _renderDcRelayPanel
        _renderDcRuleActions _renderEmptyState _renderGenericSidTag _renderModbusHealthBanner
        _renderMonitorCard _renderMonitorSection _shouldShowModbusHealthBanner _sseConnection
        _sseDebounceTimer _sseResyncHandler _tempControlsRes _tempModbusRes _updatePidUIFromSSE
        _updatePwmUIFromSSE
        _dcMaxZoom _dcMinZoom _dcPageAborted _dcTargetText _dcZoomStep _findDevIdxBySlaveAddress
        _getSystemActionDesc _renderDcLoadingPlaceholder _renderModbusDevicePanels
    `.trim().split(/\s+/)),
    // Each lazy asset owns its own names. DOM fields, module hooks, migration
    // entry points and methods used by the browser harness remain public.
    ota: Object.freeze(`
        _applyNetworkState _applyOtaCapability _handleFileSelect _otaConfigLoaded _otaConfigLoading
        _otaConfigSaving _otaEpoch _otaFreeSketchSpace _otaNetworkOnline _otaRead _otaReadController
        _otaRecoveryTimer _otaReloadTimer _pageShown _resetProgress _setBusy _setProgress
        _stopAllTimers _updateOtaStatusUI _updateProgressBar
    `.trim().split(/\s+/)),
    transfer: Object.freeze(`
        _configMigrationStatusText _configTransferByteLength _getConfigTransferLabel _normalizeConfigFileName
        _readConfigMigration _readReusablePlanRequirements _splitConfigTransferChunks _validateConfigTransferEntry
        _applyBoardMigrationPins _buildReusableConfigPlan _detectConfigFileName _matchesConfigTransferActionTarget
    `.trim().split(/\s+/)),
    fullscreen: Object.freeze(`
        _destroyed _fetchJson _getAutoRefreshIntervalMs _getEventRefreshIntervalMs _getPressureState
        _lastMonitorRefreshAt _lastNetworkRefreshAt _monitorLoadPromise _networkLoadPromise _refreshTimer
        _requestMonitorRefresh _requestNetworkRefresh _scheduleAutoRefresh _setupAutoRefresh _showCloseNotice _suspend
    `.trim().split(/\s+/)),
    ir: Object.freeze(['_irPanelActive']),
    rf: Object.freeze(['_rfPanelActive']),
    config: Object.freeze(`
        _configTransferLoading _deviceCommandPending _deviceConfigBound _deviceConfigButtons
        _deviceConfigEpoch _deviceConfigLoadSequence _deviceConfigReady _deviceConfigSavePending
        _deviceConfigSelect _deviceConfigStatus _deviceHardwareTimer _loadOtaFragment
        _mcpFragmentLoading _otaFragmentLoading _pollOTAStatus _renderDeveloperModeState
        _renderDeviceTime _runConfigTransferAction _syncInProgress _toBoolean
    `.trim().split(/\s+/)),
    network: Object.freeze(`
        _ensureWifiModalEvents _escapeHtml _filterNetworkTypesByCapabilities _isAnyStatusPanelConnected
        _loadNetworkStatusFallback _networkCanSave _networkConfigSeq _networkLoadState
        _networkStatusPollingRemaining _onNetworkTypeChange _refreshNetworkStatusSoon
        _renderWifiNote _renderWifiScanState _scheduleNetworkPageTask _setNetworkStatusLoading
        _setWifiModeNotice _showBleProvisionMessage _showNetworkStatusFailure _stopNetworkPageWork
        _stopNetworkStatusPolling _toggleStaticIPFields _updateBleProvisionUI _updateCellularStatus
        _updateEthernetStatus _updateMDNSUrlPreview _updateNetworkStatus _updateWifiStatus
    `.trim().split(/\s+/)),
    // Fixed boot-only names. Keep public loader APIs, dispatch keys,
    // request profile constants and all cross-family members intact.
    boot: Object.freeze(`
        _loadedModules _moduleCallbacks _loadedFiles _sequenceLoading _moduleLoadQueue
        _moduleLoadingCount _MAX_CONCURRENT_LOADS _completeModuleLoad _loadScriptFile
        _processQueue _startSequenceLoad _fragmentTemplates _opChain _dedupePageRoot
        _requestContext _inflightWeight _heavyInflight _cooldownUntil _backoffMs _cooldownTimer
        _seq _activeEntries _batchQueue _batchTimer _pressureState _invalidatePathCache
        _trackRequest _drain _canStartEntry _getEffectiveLimits _pickNextQueueIndex
        _getCooldownDelayMs _getActivePressureRank _flushBatch _authSeq _tryAutoLogin
        _ensurePeripheralModalTemplates _loadSidebarLogo _loginErrorText _sseReconnectTimer
        _sseReconnectDelay _sseWatchdogTimer _sseLastEventAt _sseRecoveryPending
        _sseNotifyRecovery _sseRetry _sseWatch _rebindSSEHandlers _modalKeyHandler
        _modalOverlayHandler _modalCloseHandler _ensurePeriphExecRunValueModal
        _submitPeriphExecRunValuePrompt _setPeriphExecRunValuePromptError
    `.trim().split(/\s+/))
});
// Decoded voice data occupies these slots. Uppercase suffixes are outside
// the base-36 alphabet, so later indices and new family entries stay stable.
const SLOT_REPLACEMENTS = Object.freeze({$pw: '$pW', $B2: '$BC', $B3: '$BD', $Bw: '$BW'});
const PREFIX = {execution: 'e', peripherals: 'p', protocol: 'r', control: 'g',
    ota: 'O', transfer: 'V', fullscreen: 'J', ir: 'I', rf: 'U', config: 'K', network: 'N', boot: 'B'};
const BOOT_FILES = new Set(['module-loader.js', 'page-loader.js', 'request-governor.js',
    'state-session.js', 'state-sse.js', 'state-ui.js', 'utils.js']);
// All other remote methods moved into closures. Keep the two surviving
// slots fixed, and start any new names after the original family sizes.
function privateSlot(family, index) {
    if (family === 'ir') return index ? index + 19 : 9;
    if (family === 'rf') return index ? index + 17 : 7;
    return index;
}
const MAPPING = Object.freeze(Object.fromEntries(Object.entries(PRIVATE_NAMES).flatMap(([family, names]) =>
    names.map((name, index) => {
        const slot = '$' + PREFIX[family] + privateSlot(family, index).toString(36);
        return [name, SLOT_REPLACEMENTS[slot] || slot];
    }))));
const NAME_SETS = Object.fromEntries(Object.entries(PRIVATE_NAMES).map(([family, names]) => [family, new Set(names)]));
const FILE_FAMILY = Object.fromEntries(Object.entries(FAMILY_FILES).flatMap(([family, files]) => files.map(file => [file, family])));
const BUNDLE_FAMILIES = new Map([['protocol', 'protocol'], ['device-control', 'control']]);
function bundleFamily(relative) {
    if (!relative.endsWith('.js')) return undefined;
    return BUNDLE_FAMILIES.get(relative.split(path.sep)[0].replace(/\.js$/, ''));
}
const PRIVATE_TOKEN = /\b_[A-Za-z][A-Za-z0-9_]*/g;

function walk(root, accept, result) {
    if (!fs.existsSync(root)) return;
    for (const entry of fs.readdirSync(root, {withFileTypes: true})) {
        const file = path.join(root, entry.name);
        if (entry.isDirectory()) walk(file, accept, result);
        else if (entry.isFile() && accept(file)) result.push({file, text: fs.readFileSync(file, 'utf8')});
    }
}

function readAuditSources(rootDir = ROOT) {
    const records = [];
    walk(path.join(rootDir, 'web-src'), file => /\.(?:js|html|css|json)$/.test(file), records);
    for (const directory of ['src', 'include'])
        walk(path.join(rootDir, directory), file => /\.(?:cpp|h|hpp|c|ino|json)$/.test(file), records);
    // External configuration can define data keys. Never inspect published JS:
    // its fixed private names are expected and it is not an editable consumer.
    const data = path.join(rootDir, 'data');
    if (fs.existsSync(data)) for (const entry of fs.readdirSync(data, {withFileTypes: true})) {
        const file = path.join(data, entry.name);
        if (entry.isFile() && entry.name.endsWith('.json')) records.push({file, text: fs.readFileSync(file, 'utf8')});
        else if (entry.isDirectory() && entry.name !== 'www')
            walk(file, candidate => candidate.endsWith('.json'), records);
    }
    return records;
}

function traverse(node, visit, ancestors = []) {
    if (!node || typeof node !== 'object') return;
    visit(node, ancestors);
    const parents = ancestors.concat(node);
    for (const value of Object.values(node)) {
        if (Array.isArray(value)) value.forEach(item => traverse(item, visit, parents));
        else if (value && typeof value === 'object') traverse(value, visit, parents);
    }
}

function parseSource(source, file) {
    try { return parse(source, {ecmaVersion: 'latest', sourceType: 'script'}); }
    catch (scriptError) {
        try { return parse(source, {ecmaVersion: 'latest', sourceType: 'module'}); }
        catch (_) { throw new Error('Cannot audit private-property consumer: ' + file + ': ' + scriptError.message); }
    }
}

function conditionalLiteralKeys(node) {
    if (!node) return false;
    return node.type === 'Literal' && typeof node.value === 'string' ||
        node.type === 'ConditionalExpression' && conditionalLiteralKeys(node.consequent) && conditionalLiteralKeys(node.alternate);
}

function decodeInlineEscapes(text) {
    // Conservative whole-HTML scan also covers inline handlers and scripts,
    // including numeric entities and JS escaped string literals. Scanning the
    // entire document deliberately rejects ambiguous reflected prefixes.
    return text.replace(/&#(?:x([0-9a-f]+)|([0-9]+));?/gi, (whole, hex, dec) => {
        const code = parseInt(hex || dec, hex ? 16 : 10);
        return code <= 0x10ffff ? String.fromCodePoint(code) : whole;
    }).replace(/\\(?:u\{([0-9a-f]+)\}|u([0-9a-f]{4})|x([0-9a-f]{2}))/gi, (whole, long, unit, byte) => {
        const code = parseInt(long || unit || byte, 16);
        return code <= 0x10ffff ? String.fromCodePoint(code) : whole;
    });
}

function auditPrivateRuntimeSources(records, rootDir = ROOT) {
    const runtimeDir = path.join(rootDir, 'web-src/modules/runtime');
    const mappedNames = Object.keys(MAPPING), generated = Object.values(MAPPING);
    if (mappedNames.length !== Object.values(PRIVATE_NAMES).flat().length || new Set(generated).size !== generated.length) throw new Error('Private property mapping collision');
    const found = new Set();
    for (const record of records) {
        const decodedText = decodeInlineEscapes(record.text);
        // Fail closed even for a key in an external JSON value or inline HTML.
        for (const name of generated) if (decodedText.includes(name))
            throw new Error('Generated private name already exists: ' + name + ' in ' + record.file);
        const relative = path.relative(runtimeDir, record.file);
        const boot = BOOT_FILES.has(path.relative(path.join(rootDir, 'web-src/js'), record.file));
        const family = boot ? 'boot' : bundleFamily(relative) || FILE_FAMILY[relative];
        const tokens = [...decodedText.matchAll(PRIVATE_TOKEN)].map(match => match[0]);
        for (const token of tokens) {
            for (const name of mappedNames) if (name === token) {
                if (!family || !NAME_SETS[family].has(name))
                    throw new Error('External private member consumer: ' + name + ' in ' + record.file);
                if (name === token) found.add(name);
            }
        }
        if (!family) {
            if (record.file.endsWith('.html')) {
                for (const match of decodedText.matchAll(PRIVATE_TOKEN))
                    if (mappedNames.some(name => name.startsWith(match[0])))
                        throw new Error('External reflected private prefix: ' + match[0] + ' in ' + record.file);
            }
            if (record.file.endsWith('.js')) traverse(parseSource(record.text, record.file), node => {
                // Acorn resolves escaped identifier spelling. Check the actual
                // member/identifier name as well as the raw source token scan.
                if (node.type === 'Identifier' && Object.prototype.hasOwnProperty.call(MAPPING, node.name))
                    throw new Error('External private member consumer: ' + node.name + ' in ' + record.file);
                if ((node.type !== 'Literal' || typeof node.value !== 'string') && node.type !== 'TemplateElement') return;
                const value = node.type === 'Literal' ? node.value : (node.value.cooked ?? node.value.raw);
                const prefixes = [...value.matchAll(PRIVATE_TOKEN)].map(match => match[0]);
                for (const prefix of prefixes) if (mappedNames.some(name => name.startsWith(prefix)))
                    throw new Error('External reflected private prefix: ' + prefix + ' in ' + record.file);
            });
            continue;
        }
        const tree = parseSource(record.text, record.file);
        traverse(tree, (node, ancestors) => {
            if (node.type === 'Identifier' && Object.prototype.hasOwnProperty.call(MAPPING, node.name) &&
                !NAME_SETS[family].has(node.name))
                throw new Error('External private member consumer: ' + node.name + ' in ' + record.file);
            if (node.type === 'CallExpression' && node.callee.type === 'MemberExpression' && !node.callee.computed &&
                ['_initPeripheralRemotePanel', '_showPeripheralRemoteManagement', '_getPeriphExecEventCatalog',
                    '_runConfigTransferAction'].includes(node.callee.property.name)) {
                const index = ['_getPeriphExecEventCatalog', '_runConfigTransferAction'].includes(node.callee.property.name) ? 0 : 1;
                const argument = node.arguments[index];
                if (argument?.type !== 'Literal' || typeof argument.value !== 'string' ||
                    mappedNames.some(name => name.startsWith(argument.value)))
                    throw new Error('Dynamic dispatch key is not an excluded literal in ' + record.file);
            }
            if ((node.type === 'Literal' && typeof node.value === 'string') || node.type === 'TemplateElement') {
                const text = node.type === 'Literal' ? node.value : (node.value.cooked ?? node.value.raw);
                const tokens = [...text.matchAll(PRIVATE_TOKEN)].map(match => match[0]);
                for (const token of tokens) for (const name of mappedNames)
                    if (name.startsWith(token)) throw new Error('Reflected private name/prefix must stay public: ' + token + ' in ' + record.file);
            }
            if (node.type !== 'MemberExpression' || !node.computed ||
                !(node.object.type === 'ThisExpression' ||
                  (node.object.type === 'Identifier' && (['self', 'AppState', 'ModuleLoader', 'PageLoader', 'RequestGovernor'].includes(node.object.name) ||
                    (family === 'fullscreen' && node.object.name === 'FS'))))) return;
            const property = ancestors.slice().reverse().find(parent => parent.type === 'Property' &&
                ['FunctionExpression', 'ArrowFunctionExpression'].includes(parent.value?.type));
            const method = property?.key?.name;
            // Event cache base keys and both suffixes stay public.
            if (relative === 'periph-exec-form.js' &&
                ['_clearPeriphExecEventCatalogCache', '_getPeriphExecEventCatalog'].includes(method)) return;
            if (relative === 'periph-exec-templates.js' && method === '_renderPeriphExecLazyActionPanel' &&
                conditionalLiteralKeys(node.property)) return; // Every literal is audited above.
            if (relative === 'peripherals.js' &&
                ['_initPeripheralRemotePanel', '_showPeripheralRemoteManagement'].includes(method)) return;
            // Form dispatch and timer cleanup iterate closed lists of literal keys.
            if (relative === 'network.js' && node.object.type === 'ThisExpression' &&
                ['method', 'key'].includes(node.property.name) && ancestors.some(a =>
                    a.type === 'CallExpression' && a.callee.property?.name === 'forEach' &&
                    a.callee.object?.type === 'ArrayExpression' && a.callee.object.elements.every(item =>
                        (node.property.name === 'method' ? item.elements : [item])?.every(key =>
                            key?.type === 'Literal' && typeof key.value === 'string')))) return;
            // All transfer wrappers pass one of the audited public action literals.
            if (relative === 'device-config.js' && method === '_runConfigTransferAction' &&
                node.object.type === 'ThisExpression' && node.property.name === 'action') return;
            // The delete key is one of two literal, non-mangled collections.
            if (relative === path.join('protocol', 'modbus-config.js') && method === '_deleteDevice' &&
                node.object.type === 'ThisExpression' && node.property.name === 'key' && property.value.body.body.some(item =>
                    item.type === 'VariableDeclaration' && item.declarations.some(decl =>
                        decl.id.name === 'key' && conditionalLiteralKeys(decl.init)))) return;
            // Both relay wrappers iterate literal [publicMethod, isWrite] pairs.
            if ((relative === path.join('device-control', 'modbus-ctrl.js') ||
                 relative === path.join('protocol', 'modbus-relay-motor.js')) &&
                node.object.name === 'AppState' && node.property.object?.name === 'entry' && node.property.property?.value === 0 &&
                ancestors.some(a => a.type === 'CallExpression' && a.callee.property?.name === 'forEach' &&
                    a.arguments[0]?.params?.[0]?.name === 'entry' &&
                    a.callee.object?.elements?.every(row => row?.elements?.[0]?.type === 'Literal' &&
                        typeof row.elements[0].value === 'string'))) return;
            throw new Error('Unreviewed computed AppState access in ' + record.file + ':' + node.start);
        });
    }
    const missing = mappedNames.filter(name => !found.has(name));
    if (missing.length) throw new Error('Stale private-member whitelist: ' + missing.join(', '));
    return {members: mappedNames.length, generatedNames: generated.length};
}

// Apply after the original source has passed the private-property audit.
function selectCameraSlotSource(fileName, source, enabled) {
    if (fileName === 'periph-exec-form.js') {
        const block = /^ *\/\* camera-condition:start \*\/[\s\S]*?\/\* camera-condition:end \*\/\r?\n/gm;
        if (source.match(block)?.length !== 9) throw new Error('Invalid camera condition markers');
        return enabled ? source : source.replace(block, '');
    }
    if (fileName === 'periph-exec.js') {
        const block = /^ *\/\* camera-draft:start \*\/[\s\S]*?\/\* camera-draft:end \*\/\r?\n/gm;
        if (source.match(block)?.length !== 7) throw new Error('Invalid camera draft markers');
        return enabled ? source : source.replace(block, '');
    }
    if (fileName === 'peripherals.js') {
        const block = /^ *\/\* camera-event:start \*\/[\s\S]*?\/\* camera-event:end \*\/\r?\n/gm;
        if (source.match(block)?.length !== 2) throw new Error('Invalid camera event markers');
        if (!enabled) source = source.replace(block, '');
    }
    if (enabled || !['peripherals.js', 'peripheral-save.js'].includes(fileName)) return source;
    const begin = '            // FASTBEE_CAMERA_SLOT_BEGIN';
    const end = '            // FASTBEE_CAMERA_SLOT_END';
    const start = source.indexOf(begin);
    const stop = source.indexOf(end);
    if (start < 0 || stop < start || source.lastIndexOf(begin) !== start || source.lastIndexOf(end) !== stop)
        throw new Error('Invalid camera slot markers in ' + fileName);
    return source.slice(0, start) + source.slice(stop + end.length).replace(/^\r?\n/, '');
}

// Opt-in measurement tools live in existing page bundles. Strip the complete
// sections before minification (including debug builds), with no empty placeholder.
function selectMeasurementSource(source, name, count, enabled) {
    const block = new RegExp('^ *(?:/\\*|<!--) ' + name + ':start (?:\\*/|-->)[\\s\\S]*?' +
        '(?:/\\*|<!--) ' + name + ':end (?:\\*/|-->)\\r?\\n', 'gm');
    if (source.match(block)?.length !== count || source.split(name + ':').length !== 2 * count + 1)
        throw new Error('Invalid ' + name + ' markers');
    return enabled ? source : source.replace(block, '');
}

function selectNetworkSource(source, capabilities) {
    if (!capabilities) return source;
    source = selectMeasurementSource(source, 'wifi-map', 6, capabilities.wifiMap);
    source = selectMeasurementSource(source, 'wifi-csi', 6, capabilities.wifiCsi);
    return selectMeasurementSource(source, 'network-ble', 2, capabilities.ble !== false);
}

// Preview/test writers without a capability profile retain the complete source.
function selectRemotePanelSource(fileName, source, capabilities) {
    if (fileName !== 'peripherals.js') return source;
    const ir = capabilities?.irRemote !== false, rf = capabilities?.rfLearn !== false;
    source = selectMeasurementSource(source, 'remote-manager', 3, ir || rf);
    source = selectMeasurementSource(source, 'remote-ir', 4, ir);
    return selectMeasurementSource(source, 'remote-rf', 4, rf);
}

// Preserve the complete source for the private-name audit. Select optional
// screen calibration fields only after checking the audited source identity.
function selectScreenTouchSource(fileName, source, enabled, jcDisplayPreview = false, rgb800 = false) {
    if (fileName === 'peripheral-save.js') {
        const direct = /^ *\/\* screen-rgb800:start \*\/[\s\S]*?\/\* screen-rgb800:end \*\/\r?\n/gm;
        if (source.match(direct)?.length !== 5) throw new Error('Missing direct RGB section in ' + fileName);
        if (!enabled || !rgb800) source = source.replace(direct, '');
    }
    if (fileName === 'peripheral-save.js' || fileName === 'peripherals.js') {
        const board = /^ *\/\* screen-dsi:start \*\/[\s\S]*?\/\* screen-dsi:end \*\/\r?\n/gm;
        if (source.match(board)?.length !== (fileName === 'peripheral-save.js' ? 5 : 1))
            throw new Error('Missing JC display section in ' + fileName);
        if (!enabled || !jcDisplayPreview) source = source.replace(board, '');
    }
    if (!['peripheral-save.js', 'device-config-transfer.js'].includes(fileName)) return source;
    const section = /\/\* screen-xpt:start \*\/[\s\S]*?\/\* screen-xpt:end \*\//g;
    if (source.match(section)?.length !== (fileName === 'peripheral-save.js' ? 3 : 1))
        throw new Error('Missing XPT2046 section in ' + fileName);
    return enabled ? source : source.replace(section, '');
}

function createPrivateRuntimeMinifier(rootDir = ROOT, records = readAuditSources(rootDir)) {
    auditPrivateRuntimeSources(records, rootDir);
    const inputs = new Map(records.filter(record => path.dirname(record.file) === path.join(rootDir, 'web-src/modules/runtime'))
        .map(record => [path.basename(record.file), record.text]));
    const runtimeDir = path.join(rootDir, 'web-src/modules/runtime');
    const bundled = new Map(records.filter(r => bundleFamily(path.relative(runtimeDir, r.file)))
        .map(r => [r.file, r.text.replace(/^\uFEFF/, '')]));
    const mangleFamily = family => ({properties: {
        regex: new RegExp('^(?:' + PRIVATE_NAMES[family].join('|') + ')$'), keep_quoted: true
    }});
    // The same predetermined cache serves direct and bundled runtime writers.
    const nameCache = {props: {props: Object.fromEntries(Object.entries(MAPPING).map(([key, value]) => ['$' + key, value]))}};
    return {
        bootOptions() {
            return {properties: mangleFamily('boot').properties, nameCache};
        },
        minifyBundle(directory, files, source) {
            const family = BUNDLE_FAMILIES.get(directory);
            if (!family || !files.length) throw new Error('Unknown runtime bundle: ' + directory);
            for (const [file, text] of files) {
                const relative = path.relative(runtimeDir, file);
                if (family !== bundleFamily(relative) || bundled.get(file) !== text)
                    throw new Error('Bundle input changed after private-member audit: ' + relative);
            }
            return minify_sync(source, {
                compress: {passes: 2},
                format: {quote_style: family === 'control' ? 1 : 0},
                mangle: mangleFamily(family),
                nameCache
            }).code;
        },
        minify(fileName, source, capabilities) {
            const family = FILE_FAMILY[fileName];
            if (!family) throw new Error('No reviewed private runtime family: ' + fileName);
            const original = inputs.get(fileName);
            if (!original || !source.includes(original.trim()))
                throw new Error('Runtime input changed after private-member audit: ' + fileName);
            if (capabilities) source = require('./optional-device-features').selectSource(source, capabilities);
            if (fileName === 'network.js') source = selectNetworkSource(source, capabilities);
            if (fileName === 'periph-exec-sensor.js')
                source = selectMeasurementSource(source, 'engineering-preview', 2, capabilities?.engineeringPreview === true);
            source = selectScreenTouchSource(fileName, source, capabilities?.screenPanel === true,
                capabilities?.jcDisplayPreview === true, capabilities?.rgb800 === true);
            source = selectCameraSlotSource(fileName, source, capabilities?.camera === true);
            source = selectRemotePanelSource(fileName, source, capabilities);
            const ordinary = ['periph-exec.js', 'periph-exec-form.js', 'peripherals.js', 'peripheral-io.js',
                'device-config-transfer.js', 'device-config.js', 'network.js', 'peripheral-save.js', 'periph-exec-templates.js'].includes(fileName);
            return minify_sync(source, {
                compress: {passes: 2, global_defs: fileName === 'periph-exec-templates.js' && capabilities
                    ? {FASTBEE_WEB_VOICE_DRAFT: capabilities.voiceChat === true}
                    : fileName === 'network.js' && capabilities ? {
                        FASTBEE_WEB_ETHERNET: capabilities.ethernet !== false,
                        FASTBEE_WEB_CELLULAR: capabilities.cellular !== false
                    } : {}},
                // Reviewed printer-only choices. They change literal delimiters,
                // never values, public keys, compression safety or function names.
                format: {quote_style: ({'periph-exec.js': 2, 'periph-exec-form.js': 1,
                    'periph-exec-modbus.js': 1, 'peripherals.js': 2, 'peripheral-io.js': 1,
                    'periph-exec-sensor.js': 1, 'device-config.js': 1, 'network.js': 1,
                    'peripheral-save.js': 1})[fileName] || 0},
                mangle: mangleFamily(family),
                ...(ordinary ? {} : {keep_fnames: true}),
                nameCache
            }).code;
        }
    };
}

let sharedMinifier;
function privateBootOptions() {
    if (!sharedMinifier) sharedMinifier = createPrivateRuntimeMinifier();
    return sharedMinifier.bootOptions();
}
function minifyPrivateRuntimeJS(fileName, source, capabilities) {
    if (!sharedMinifier) sharedMinifier = createPrivateRuntimeMinifier();
    return sharedMinifier.minify(fileName, source, capabilities);
}
function minifyPrivateBundleJS(directory, files, source) {
    if (!sharedMinifier) sharedMinifier = createPrivateRuntimeMinifier();
    return sharedMinifier.minifyBundle(directory, files, source);
}
function isPrivateRuntimeModule(fileName) { return Object.prototype.hasOwnProperty.call(FILE_FAMILY, fileName); }

module.exports = {minifyPrivateRuntimeJS, minifyPrivateBundleJS, privateBootOptions, isPrivateRuntimeModule, createPrivateRuntimeMinifier, selectCameraSlotSource, selectScreenTouchSource,
    selectMeasurementSource, selectNetworkSource, selectRemotePanelSource, auditPrivateRuntimeSources, readAuditSources, PRIVATE_NAMES, FAMILY_FILES, MAPPING};

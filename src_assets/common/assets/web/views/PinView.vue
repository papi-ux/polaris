<template>
  <div class="page-shell">
    <section v-if="!setupMethod" class="page-header">
      <div class="page-heading">
        <div class="section-kicker">{{ $t('navbar.pairing') }}</div>
        <h1 class="page-title">{{ $t('pin.page_title') }}</h1>
        <p class="page-subtitle">
          {{ $t('pin.page_subtitle') }}
          <a href="https://papi-ux.com/docs/devices/" target="_blank" rel="noopener" class="focus-ring text-ice hover:underline">{{ $t('pin.pairing_docs_link') }}</a>
        </p>
        <div class="page-meta">
          <span class="meta-pill">{{ $t('pin.saved_count', { count: pairedCount }) }}</span>
          <span class="meta-pill">{{ activePairingMethodLabel }}</span>
        </div>
      </div>
    </section>

    <div v-if="!setupMethod" class="flex flex-wrap items-center justify-between gap-2 text-sm text-storm">
      <span>Separate sign-ins and saves are managed in Spaces.</span>
      <router-link to="/spaces" class="focus-ring rounded px-1 py-2 text-ice hover:underline">Open Spaces</router-link>
    </div>

    <section id="pair_device" class="section-card">
      <div class="flex flex-col gap-4 lg:flex-row lg:items-end lg:justify-between">
        <div class="min-w-0">
          <div class="section-kicker">{{ $t('pin.pair_device') }}</div>
          <h2 class="section-title">{{ $t('pin.pair_a_device') }}</h2>
        </div>
      </div>

      <div v-if="!setupMethod" class="pairing-methods mt-5 grid gap-3 lg:grid-cols-3">
        <SelectableCard
          v-for="method in pairingMethods"
          :key="method.key"
          :selected="currentTab === method.key"
          :card-class="['pairing-method-card rounded-xl border px-4 py-3 transition-[border-color,background-color,box-shadow] duration-200', currentTab === method.key
            ? 'border-ice/40 bg-twilight/70 shadow-[0_0_32px_color-mix(in_srgb,var(--color-accent)_12%,transparent)]'
            : 'border-storm/20 bg-deep/40 hover:border-storm/40 hover:bg-twilight/30']"
          @click="switchTab(method.key)"
        >
          <div class="flex items-center justify-between gap-3">
            <div class="text-sm font-semibold text-silver">{{ $t(method.titleKey) }}</div>
            <span
              v-if="method.badgeKey"
              class="rounded-full border px-2 py-0.5 text-[10px] font-medium uppercase tracking-eyebrow"
              :class="method.badgeTone === 'recommended'
                ? 'border-ice/30 bg-ice/10 text-ice'
                : 'border-warning/25 bg-warning/10 text-warning-bright'"
            >
              {{ $t(method.badgeKey) }}
            </span>
          </div>
          <p v-if="currentTab === method.key" class="mt-2 text-xs text-storm">{{ $t(method.descKey) }}</p>
        </SelectableCard>
      </div>

      <div class="pairing-flow-strip mt-5">
        <div class="pairing-flow-copy">
          <span class="meta-pill">{{ activePairingMethodLabel }}</span>
          <p class="pairing-flow-text">{{ activePairingSummary }}</p>
        </div>
        <div class="pairing-inline-note">
          <span class="pairing-inline-note-label">{{ $t('_common.warning') }}</span>
          <span>{{ $t('pin.review_access_warning') }}</span>
        </div>
      </div>

      <div v-if="currentTab !== 'TOFU'" class="mt-5 rounded-xl border border-storm/20 bg-void/40 p-4">
        <div class="flex flex-col gap-3 lg:flex-row lg:items-center lg:justify-between">
          <div class="min-w-0">
            <div class="text-[10px] font-semibold uppercase tracking-eyebrow text-storm">{{ $t('pin.pairing_access') }}</div>
            <h3 class="mt-2 text-base font-semibold text-silver">{{ $t('pin.pairing_access_title') }}</h3>
            <p class="mt-1 text-sm text-storm">
              {{ $t('pin.pairing_access_desc') }}
              <a href="https://papi-ux.com/docs/troubleshooting/#paired-client-gets-permission-denied-403-when-starting-a-stream" target="_blank" rel="noopener" class="focus-ring text-ice hover:underline">{{ $t('pin.access_docs_link') }}</a>
            </p>
          </div>
          <span class="rounded-full border px-2.5 py-1 text-xs font-medium" :class="accessToneClass(permissionPresetMask(selectedAccessPreset) || 0)">
            {{ selectedPairingAccessLabel }}
          </span>
        </div>
        <div class="mt-4 grid gap-2 sm:grid-cols-2 xl:grid-cols-4" role="radiogroup" :aria-label="$t('pin.pairing_access_title')">
          <button
            v-for="preset in pairingPermissionPresets"
            :key="preset.key"
            type="button"
            role="radio"
            class="selectable-card focus-ring rounded-xl border px-3 py-3 transition-all duration-200"
            :class="selectedAccessPreset === preset.key
              ? preset.activeClass
              : 'border-storm/30 bg-deep/40 text-storm hover:border-storm/50 hover:text-silver'"
            :aria-checked="selectedAccessPreset === preset.key"
            :disabled="otpConfigurationLocked"
            @click="selectedAccessPreset = preset.key"
          >
            <span class="flex items-center justify-between gap-2">
              <span class="text-sm font-semibold">{{ $t(preset.labelKey) }}</span>
              <span
                v-if="preset.recommended"
                class="rounded-full border border-success/30 bg-success/10 px-2 py-0.5 text-[10px] font-medium uppercase tracking-eyebrow text-success-bright"
              >
                {{ $t('pin.method_recommended') }}
              </span>
            </span>
            <span class="mt-1.5 block text-xs font-normal leading-relaxed opacity-80">
              {{ $t(preset.descriptionKey) }}
            </span>
          </button>
        </div>
        <div class="mt-4 rounded-xl border border-storm/20 bg-deep/40 p-3">
          <Checkbox
            id="temporary-pairing-authorization"
            label="pin.temporary_authorization"
            desc="pin.temporary_authorization_desc"
            v-model="temporaryAuthorization"
            default="false"
            :disabled="otpConfigurationLocked"
          />
        </div>
      </div>

      <div class="pairing-stage mt-5">
        <div class="pairing-main space-y-4">
          <section v-if="currentTab === 'TOFU'" class="surface-subtle p-5">
            <div class="flex flex-col gap-4 lg:flex-row lg:items-start lg:justify-between">
              <div class="min-w-0">
                <h3 class="section-title">{{ $t('pin.method_trusted_network') }}</h3>
                <p class="mt-2 text-sm text-storm">{{ $t('pin.trusted_network_desc') }}</p>
              </div>
              <a
                href="#/config#encryption_and_trust"
                class="focus-ring dashboard-action-button dashboard-action-button-primary"
              >
                {{ $t('pin.configure_network') }}
              </a>
            </div>

            <div class="mt-5">
              <div class="mb-2 text-xs font-medium uppercase tracking-eyebrow text-storm">{{ $t('pin.trusted_subnets_label') }}</div>
              <div v-if="tofuSubnets.length > 0" class="flex flex-wrap gap-2">
                <code
                  v-for="(subnet, i) in tofuSubnets"
                  :key="i"
                  class="rounded-lg border border-storm/20 bg-void/50 px-3 py-2 text-sm font-mono text-silver"
                >
                  {{ subnet }}
                </code>
              </div>
              <div v-else class="rounded-xl border border-storm/20 bg-void/50 px-4 py-3 text-sm text-storm">
                {{ $t('pin.trusted_network_empty') }}
              </div>
            </div>
          </section>

          <form
            v-if="currentTab === 'PIN'"
            class="surface-subtle p-5"
            @submit.prevent="registerDevice"
          >
            <div class="min-w-0">
              <h3 class="section-title">{{ $t('pin.manual_pin_title') }}</h3>
              <p class="mt-2 text-sm text-storm">{{ $t('pin.manual_pin_desc') }}</p>
            </div>

            <div class="mt-5 grid gap-4">
              <div>
                <label for="pairing-request" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.pending_request') }}</label>
                <select id="pairing-request" v-model="selectedPairingId" class="settings-input" required :disabled="pinSubmitting">
                  <option value="" disabled>{{ $t('pin.pending_select') }}</option>
                  <option v-for="pairing in pendingPairings" :key="pairing.id" :value="pairing.id">
                    {{ pairing.name || $t('pin.pending_unnamed') }} — {{ pairing.address }}
                  </option>
                </select>
                <p class="mt-2 text-sm text-storm">{{ $t('pin.pending_identity_help') }}</p>
                <p v-if="!pendingPairings.length" class="mt-2 text-sm text-storm">{{ $t('pin.pending_empty') }}</p>
                <p v-if="pairingListError" role="alert" class="mt-2 text-sm text-danger">{{ $t('pin.pending_load_failed') }}</p>
                <button type="button" class="focus-ring mt-2 text-sm text-ice" @click="refreshPairings">{{ $t('pin.pending_refresh') }}</button>
              </div>
              <div>
                <label for="pin-input" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.pin_code') }}</label>
                <input
                  id="pin-input"
                  v-model="pinCode"
                  name="pairing_pin"
                  autocomplete="one-time-code"
                  inputmode="numeric"
                  pattern="[0-9]{4}"
                  maxlength="4"
                  required
                  :title="$t('pin.pin_code_title')"
                  class="settings-input"
                  :placeholder="$t('pin.pin_code_placeholder')"
                />
              </div>

              <div>
                <label for="name-input" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.device_name_label') }}</label>
                <input
                  id="name-input"
                  v-model="pinDeviceName"
                  name="pairing_device_name"
                  autocomplete="off"
                  class="settings-input"
                  :placeholder="$t('pin.device_name_placeholder')"
                />
              </div>

              <div class="flex flex-wrap items-center gap-3">
                <button
                  type="submit"
                  :disabled="!selectedPairingId || pinSubmitting"
                  class="focus-ring dashboard-action-button dashboard-action-button-primary"
                >
                  {{ $t('pin.send') }}
                </button>
                <button type="button" class="focus-ring dashboard-action-button" :disabled="!selectedPairingId || pinSubmitting" @click="cancelSelectedPairing">{{ $t('pin.pending_cancel') }}</button>
              </div>
            </div>

            <div
              v-if="pinMessage"
              class="mt-4 rounded-lg border-l-4 p-3 text-silver"
              :class="pinStatus === 'success'
                ? 'border-success bg-twilight/50'
                : 'border-danger bg-twilight/50'"
            >
              {{ pinMessage }}
            </div>
          </form>

          <form
            v-if="currentTab === 'OTP'"
            class="surface-subtle p-5"
            @submit.prevent="requestOTP"
          >
            <div class="flex flex-col gap-5 lg:grid lg:grid-cols-[minmax(0,0.95fr)_minmax(220px,0.85fr)]">
              <div class="space-y-4">
                <div class="min-w-0">
                  <h3 class="section-title">{{ $t(otp && !hostAddr ? 'pin.qr_needs_host' : otp ? 'pin.qr_ready_title' : 'pin.qr_title') }}</h3>
                  <p v-if="!otp || hostAddr" class="mt-2 text-sm text-storm">{{ $t(otp ? 'pin.qr_ready_desc' : 'pin.qr_desc') }}</p>
                </div>

                <div v-if="editingHost" class="grid gap-3">
                  <div>
                    <label for="otp-host" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.host_address') }}</label>
                    <input
                      id="otp-host"
                      v-model="draftHostAddr"
                      name="otp_host"
                      autocomplete="off"
                      spellcheck="false"
                      class="settings-input"
                      :placeholder="$t('pin.host_address_placeholder')"
                    />
                  </div>
                  <div>
                    <label for="otp-port" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.host_port') }}</label>
                    <input
                      id="otp-port"
                      v-model="draftHostPort"
                      name="otp_port"
                      autocomplete="off"
                      inputmode="numeric"
                      spellcheck="false"
                      class="settings-input"
                      :placeholder="$t('pin.host_port_placeholder')"
                    />
                  </div>
                  <div class="flex gap-3">
                    <button
                      type="button"
                      class="focus-ring dashboard-action-button dashboard-action-button-primary"
                      :disabled="!canSaveHost"
                      @click="saveHost"
                    >
                      {{ $t('_common.save') }}
                    </button>
                    <button
                      type="button"
                      class="focus-ring dashboard-action-button dashboard-action-button-ghost"
                      @click="editHost"
                    >
                      {{ $t('_common.cancel') }}
                    </button>
                  </div>
                </div>

                <div v-else class="grid gap-4">
                  <div>
                    <label for="otp-passphrase" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.otp_passphrase') }}</label>
                    <input
                      id="otp-passphrase"
                      v-model="passphrase"
                      name="otp_passphrase"
                      autocomplete="off"
                      pattern="[0-9a-zA-Z]{4,}"
                      required
                      spellcheck="false"
                      class="settings-input"
                      :placeholder="$t('pin.otp_passphrase_placeholder')"
                    />
                  </div>

                  <div>
                    <label for="otp-device-name" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.device_name_label') }}</label>
                    <input
                      id="otp-device-name"
                      v-model="deviceName"
                      name="otp_device_name"
                      autocomplete="off"
                      class="settings-input"
                      :placeholder="$t('pin.device_name_placeholder')"
                    />
                  </div>

                  <div class="flex flex-wrap items-center gap-3">
                    <button
                      type="submit"
                      class="focus-ring dashboard-action-button dashboard-action-button-primary gap-2"
                    >
                      <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                        <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M12 4v1m6 11h2m-6 0h-2v4m0-11v3m0 0h.01M12 12h4.01M16 20h4M4 12h4m12 0h.01M5 8h2a1 1 0 001-1V5a1 1 0 00-1-1H5a1 1 0 00-1 1v2a1 1 0 001 1zm12 0h2a1 1 0 001-1V5a1 1 0 00-1-1h-2a1 1 0 00-1 1v2a1 1 0 001 1zM5 20h2a1 1 0 001-1v-2a1 1 0 00-1-1H5a1 1 0 00-1 1v2a1 1 0 001 1z"/>
                      </svg>
                      {{ otp ? $t('pin.regenerate_qr') : $t('pin.generate_qr') }}
                    </button>
                  </div>
                </div>
              </div>

              <div class="rounded-2xl border border-storm/20 bg-void/50 p-4">
                <div v-if="otp && hostAddr" class="flex flex-col items-center text-center">
                  <div class="text-[10px] font-semibold uppercase tracking-eyebrow text-storm">{{ $t('pin.scan_with_nova') }}</div>
                  <div id="qrRef" class="mt-3 flex justify-center"></div>
                  <div class="mt-3 text-xs text-storm">{{ $t('pin.scan_or_open') }}</div>
                  <div class="mt-2 flex items-center gap-2 break-all text-sm text-silver">
                    <a class="text-ice hover:text-ice/80" :href="deepLink">{{ `art://${hostAddr}:${hostPort}` }}</a>
                    <button
                      type="button"
                      class="text-storm transition-colors hover:text-ice"
                      :aria-label="$t('pin.edit_host')"
                      @click="editHost"
                    >
                      <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                        <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M11 5H6a2 2 0 00-2 2v11a2 2 0 002 2h11a2 2 0 002-2v-5m-1.414-9.414a2 2 0 112.828 2.828L11.828 15H9v-2.828l8.586-8.586z"/>
                      </svg>
                    </button>
                  </div>
                  <div class="mt-4 text-xs text-storm">{{ $t('pin.or_enter_pin') }}</div>
                  <h4 class="mt-2 text-3xl font-bold tracking-[0.3em] text-ice">{{ otp }}</h4>
                </div>
                <div v-else-if="otp" class="space-y-3" data-qr-needs-host>
                  <p role="status" class="text-sm text-support">{{ $t('pin.qr_needs_host_help') }}</p>
                  <button v-if="!editingHost" type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" @click="editHost">{{ $t('pin.edit_host') }}</button>
                </div>
                <div v-else class="space-y-3">
                  <div class="text-sm font-medium text-silver">{{ $t('pin.qr_preview_title') }}</div>
                  <p class="text-sm text-storm">{{ $t('pin.qr_preview_desc') }}</p>
                  <div class="rounded-xl border border-dashed border-storm/30 bg-deep/50 px-4 py-8 text-center text-sm text-storm">
                    {{ $t('pin.qr_waiting') }}
                  </div>
                </div>
              </div>
            </div>

            <div
              v-if="otpMessage"
              class="mt-4 rounded-lg border-l-4 p-3 text-silver"
              :class="otpStatus === 'success'
                ? 'border-success bg-twilight/50'
                : otpStatus === 'danger'
                  ? 'border-danger bg-twilight/50'
                  : 'border-warning bg-twilight/50'"
            >
              {{ otpMessage }}
            </div>
          </form>
        </div>
      </div>
    </section>

    <p v-if="setupMethod && clientsLoaded" class="text-sm text-support" role="status">{{ $t('guided.paired', { count: clients.length }) }}</p>
    <template v-if="!setupMethod">
    <div v-if="!clientsLoaded" class="space-y-3">
      <Skeleton type="card" />
      <Skeleton type="card" />
    </div>

    <section id="device_management" v-else class="section-card overflow-hidden">
      <div class="p-5">
        <div class="flex flex-col gap-4 lg:flex-row lg:items-start lg:justify-between">
          <div class="min-w-0">
            <div class="section-kicker">{{ $t('pin.paired_devices') }}</div>
            <h2 id="unpair" class="section-title">{{ $t('pin.saved_devices') }}</h2>
          </div>
          <div class="pairing-device-toolbar flex flex-wrap items-center gap-2">
            <span class="meta-pill">{{ $t('pin.saved_count', { count: pairedCount }) }}</span>
            <span class="meta-pill">{{ $t('pin.connected_count', { count: connectedCount }) }}</span>
            <button
              type="button"
              class="focus-ring dashboard-action-button dashboard-action-button-danger"
              :disabled="unpairAllPressed || clients.length === 0"
              @click="unpairAll"
            >
              {{ $t('pin.unpair_all') }}
            </button>
          </div>
        </div>

        <div v-if="showApplyMessage" class="mt-4 flex items-center gap-3 rounded-lg border-l-4 border-success bg-twilight/50 p-3 text-silver">
          <div><b>{{ $t('_common.success') }}</b> {{ $t('pin.unpair_single_success') }}</div>
          <button
            type="button"
            class="ml-auto rounded-lg bg-ice/20 px-3 py-1 text-sm text-ice transition hover:bg-ice/30"
            @click="clickedApplyBanner"
          >
            {{ $t('_common.dismiss') }}
          </button>
        </div>
        <div v-if="unpairAllStatus === true" class="mt-4 rounded-lg border-l-4 border-success bg-twilight/50 p-3 text-silver">
          {{ $t('pin.unpair_all_success') }}
        </div>
        <div v-if="unpairAllStatus === false" class="mt-4 rounded-lg border-l-4 border-danger bg-twilight/50 p-3 text-silver">
          {{ $t('pin.unpair_all_error') }}
        </div>
      </div>

      <div class="border-t border-storm/30 p-5">
        <div v-if="clients.length === 0" class="rounded-2xl border border-storm/20 bg-deep/40 p-6 text-center">
          <em class="text-storm">{{ $t('pin.unpair_single_no_devices') }}</em>
        </div>

        <div v-else class="space-y-4">
          <article
            v-for="client in clients"
            :key="client.uuid"
            :class="client.editing
              ? 'fixed inset-0 z-50 flex items-center justify-end bg-black/70 p-4 sm:p-6'
              : 'rounded-2xl border border-storm/20 bg-deep/40'"
            :role="client.editing ? 'dialog' : undefined"
            :aria-modal="client.editing ? 'true' : undefined"
            :aria-labelledby="client.editing ? `client-edit-title-${client.uuid}` : undefined"
            tabindex="-1"
            @click.self="cancelEdit(client)"
            @keydown.esc.stop.prevent="cancelEdit(client)"
          >
            <div v-if="client.editing" class="w-full max-w-[1120px] max-h-[calc(100vh-2rem)] overflow-y-auto rounded-2xl border border-storm/20 bg-deep/95 shadow-[0_24px_80px_rgba(0,0,0,0.55)]">
            <div class="p-5">
              <div class="pairing-client-toolbar flex flex-col gap-4 lg:flex-row lg:items-start lg:justify-between">
                <div>
                  <div class="text-[10px] font-semibold uppercase tracking-eyebrow text-storm">{{ $t('pin.edit_access') }}</div>
                  <h3 :id="`client-edit-title-${client.uuid}`" class="mt-2 text-lg font-semibold text-silver">
                    {{ clientDisplayName(client) || $t('pin.unpair_single_unknown') }}
                  </h3>
                  <p v-if="clientAliasName(client)" class="mt-1 text-xs text-storm">
                    {{ $t('pin.saved_as', { name: client.name }) }}
                  </p>
                  <p class="mt-2 text-sm text-storm">{{ $t('pin.edit_access_copy') }}</p>
                </div>
                <div class="pairing-client-actions flex flex-wrap items-center gap-2">
                  <span
                    class="rounded-full border px-2.5 py-1 text-xs font-medium"
                    :class="client.connected
                      ? 'border-success/30 bg-success/10 text-success'
                      : 'border-storm/30 bg-deep/60 text-storm'"
                  >
                    {{ client.connected ? $t('pin.status_connected') : $t('pin.status_offline') }}
                  </span>
                  <span
                    class="rounded-full border px-2.5 py-1 text-xs font-medium"
                    :class="accessToneClass(client.editPerm)"
                  >
                    {{ accessPresetLabel(client.editPerm) }}
                  </span>
                  <span
                    class="rounded-full border px-2.5 py-1 text-xs font-medium"
                    :class="clientFamilyToneClass(client)"
                  >
                    {{ clientFamilyLabel(client) }}
                  </span>
                  <span
                    class="rounded-full border px-2.5 py-1 text-xs font-medium"
                    :class="recommendationToneClass(clientRecommendationState(client))"
                  >
                    {{ clientRecommendationState(client).label }}
                  </span>
                  <button
                    type="button"
                    class="focus-ring dashboard-action-button dashboard-action-button-primary"
                    @click="saveClient(client)"
                  >
                    {{ $t('_common.save') }}
                  </button>
                  <button
                    type="button"
                    class="focus-ring dashboard-action-button dashboard-action-button-ghost"
                    @click="cancelEdit(client)"
                  >
                    {{ $t('_common.cancel') }}
                  </button>
                </div>
              </div>

              <section class="mt-5 rounded-2xl border border-storm/20 bg-void/40 p-4" data-client-host-view :data-client-host-view-state="hostViewState">
                <div class="text-[10px] font-semibold uppercase tracking-eyebrow text-storm">{{ $t('pin.host_view_kicker') }}</div>
                <h4 class="mt-2 text-base font-semibold text-silver">{{ $t('pin.host_view_title') }}</h4>
                <p class="mt-1 text-sm text-storm">{{ $t('pin.host_view_desc') }}</p>
                <div v-if="hostViewState === 'loading'" class="mt-3 text-sm text-storm">{{ $t('pin.host_view_loading') }}</div>
                <div v-else-if="hostViewState === 'unavailable'" class="mt-3 text-sm text-storm">{{ $t('pin.host_view_unavailable') }}</div>
                <div v-else-if="hostViewRows.length === 0" class="mt-3 text-sm text-storm">{{ $t('pin.host_view_empty') }}</div>
                <div v-else class="mt-3 grid gap-2 sm:grid-cols-2 xl:grid-cols-5">
                  <StatTile v-for="row in hostViewRows" :key="row.key" :label="row.label" :value="row.value" :note="row.note" />
                </div>
              </section>

              <div class="mt-4 grid gap-4 xl:grid-cols-[minmax(0,1.05fr)_minmax(320px,0.95fr)]">
                <section class="rounded-2xl border border-storm/20 bg-void/40 p-4">
                  <div class="text-[10px] font-semibold uppercase tracking-eyebrow text-storm">{{ $t('pin.identity_access') }}</div>
                  <h4 class="mt-2 text-base font-semibold text-silver">{{ $t('pin.access_presets') }}</h4>
                  <p class="mt-2 text-sm text-storm">{{ $t('pin.access_presets_desc') }}</p>

                  <div class="mt-4">
                    <label :for="`client-name-${client.uuid}`" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.device_name_label') }}</label>
                    <input
                      :id="`client-name-${client.uuid}`"
                      v-model="client.editName"
                      autocomplete="off"
                      class="settings-input"
                      :placeholder="$t('pin.device_name_placeholder')"
                      @keyup.enter="saveClient(client)"
                    />
                  </div>

                  <div class="mt-4 flex flex-wrap gap-2">
                    <button
                      v-for="preset in permissionPresets"
                      :key="preset.key"
                      type="button"
                      class="rounded-lg border px-3 py-2 text-sm font-medium transition-all duration-200"
                      :class="permissionPresetKey(client.editPerm) === preset.key
                        ? preset.activeClass
                        : 'border-storm/30 bg-deep/40 text-storm hover:border-storm/50 hover:text-silver'"
                      @click="applyPermissionPreset(client, preset.key)"
                    >
                      {{ $t(preset.labelKey) }}
                    </button>
                  </div>

                  <details class="mt-4 rounded-xl border border-storm/20 bg-deep/40 p-4">
                    <summary class="cursor-pointer list-none text-sm font-medium text-silver">
                      {{ $t('pin.fine_tune_permissions') }}
                    </summary>
                    <div class="mt-4 flex flex-wrap gap-4">
                      <div v-for="group in permissionGroups" :key="group.name" class="flex min-w-[180px] flex-col gap-2">
                        <div class="text-xs font-medium uppercase tracking-eyebrow text-storm">{{ group.name }}</div>
                        <button
                          v-for="perm in group.permissions"
                          :key="perm.name"
                          type="button"
                          class="rounded-lg border px-2 py-1 text-left text-xs transition"
                          :disabled="isSuppressed(client.editPerm, perm.name, perm.suppressed_by)"
                          :class="(isSuppressed(client.editPerm, perm.name, perm.suppressed_by) || checkPermission(client.editPerm, perm.name))
                            ? 'border-success bg-success/20 text-success'
                            : 'border-storm bg-deep text-storm hover:border-ice hover:text-silver'"
                          @click="togglePermission(client, perm.name)"
                        >
                          {{ $t(`permissions.${perm.name}`) }}
                        </button>
                      </div>
                    </div>
                  </details>

                  <div class="mt-4 space-y-3">
                    <Checkbox
                      :id="`enable_legacy_ordering-${client.uuid}`"
                      class=""
                      label="pin.enable_legacy_ordering"
                      desc="pin.enable_legacy_ordering_desc"
                      v-model="client.editEnableLegacyOrdering"
                      default="true"
                    />

                    <Checkbox
                      v-if="platform === 'windows'"
                      :id="`always_use_virtual_display-${client.uuid}`"
                      class=""
                      label="pin.always_use_virtual_display"
                      desc="pin.always_use_virtual_display_desc"
                      v-model="client.editAlwaysUseVirtualDisplay"
                      default="false"
                    />

                    <Checkbox
                      v-if="platform === 'linux'"
                      :id="`close_desktop_steam-${client.uuid}`"
                      class=""
                      label="pin.close_desktop_steam"
                      desc="pin.close_desktop_steam_desc"
                      v-model="client.editCloseDesktopSteam"
                      default="false"
                    />

                    <Checkbox
                      :id="`allow_client_commands-${client.uuid}`"
                      class=""
                      label="pin.allow_client_commands"
                      desc="pin.allow_client_commands_desc"
                      v-model="client.editAllowClientCommands"
                      default="true"
                    />

                    <Checkbox
                      :id="`temporary-authorization-${client.uuid}`"
                      label="pin.temporary_authorization"
                      desc="pin.temporary_authorization_desc"
                      v-model="client.editTemporaryAuthorization"
                      default="false"
                    />
                  </div>

                  <!-- A stored host approval, kept apart from the permission presets and groups above. -->
                  <RecordingApprovalToggle
                    class="mt-4"
                    :id-suffix="client.uuid"
                    v-model:approved="client.editRecordingAuthorized"
                    :guest="client.editTemporaryAuthorization === true"
                  />
                </section>

                <section class="rounded-2xl border border-storm/20 bg-void/40 p-4">
                  <div class="flex items-start justify-between gap-4">
                    <div>
                      <div class="text-[10px] font-semibold uppercase tracking-eyebrow text-storm">{{ $t('pin.display_profile') }}</div>
                      <h4 class="mt-2 text-base font-semibold text-silver">{{ $t('pin.display_profile') }}</h4>
                      <p class="mt-2 text-sm text-storm">{{ $t('pin.display_profile_desc') }}</p>
                    </div>
                    <button
                      type="button"
                      class="inline-flex h-7 items-center justify-center gap-1.5 rounded-lg border border-accent/30 px-2.5 text-xs font-medium text-accent transition-all duration-200 hover:bg-accent/10 disabled:opacity-50"
                      :disabled="aiLoading"
                      @click="fetchAiSuggestion(client)"
                    >
                      <svg v-if="aiLoading && aiSuggestionFor === (client.editName || client.name)" class="h-3 w-3 animate-spin" fill="none" viewBox="0 0 24 24" aria-hidden="true">
                        <circle class="opacity-25" cx="12" cy="12" r="10" stroke="currentColor" stroke-width="4" />
                        <path class="opacity-75" fill="currentColor" d="M4 12a8 8 0 018-8V0C5.373 0 0 5.373 0 12h4z" />
                      </svg>
                      <svg v-else class="h-3 w-3" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                        <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M9.663 17h4.673M12 3v1m6.364 1.636l-.707.707M21 12h-1M4 12H3m3.343-5.657l-.707-.707m2.828 9.9a5 5 0 117.072 0l-.548.547A3.374 3.374 0 0014 18.469V19a2 2 0 11-4 0v-.531c0-.895-.356-1.754-.988-2.386l-.548-.547z" />
                      </svg>
                      {{ $t('pin.ai_suggest') }}
                    </button>
                  </div>

                  <div
                    v-if="aiSuggestion && aiSuggestionFor === (client.editName || client.name)"
                    class="mt-4 rounded-xl border border-accent/20 bg-accent/5 p-3"
                  >
                    <div class="flex items-center justify-between gap-3">
                      <div class="flex items-center gap-2">
                        <span class="text-sm font-medium text-accent">{{ $t('pin.ai_suggestion') }}</span>
                        <span class="text-xs text-storm">{{ aiSuggestion.source }}</span>
                      </div>
                      <button
                        type="button"
                        class="text-storm transition-colors hover:text-silver"
                        :aria-label="$t('_common.dismiss')"
                        @click="dismissSuggestion"
                      >
                        <svg class="h-3.5 w-3.5" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                          <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M6 18L18 6M6 6l12 12" />
                        </svg>
                      </button>
                    </div>
                    <div class="mt-2 flex flex-wrap gap-x-4 gap-y-1 text-sm">
                      <span v-if="aiSuggestion.display_mode" class="text-silver/60">{{ $t('pin.mode_short') }} <span class="font-medium text-silver">{{ aiSuggestion.display_mode }}</span></span>
                      <span v-if="aiSuggestion.target_bitrate_kbps" class="text-silver/60">{{ $t('pin.bitrate_short') }} <span class="font-medium text-silver">{{ (aiSuggestion.target_bitrate_kbps / 1000).toFixed(0) }} Mbps</span></span>
                      <span v-if="aiSuggestion.color_range != null" class="text-silver/60">{{ $t('pin.color_short') }} <span class="font-medium text-silver">{{ colorRangeLabel(aiSuggestion.color_range) }}</span></span>
                      <span v-if="aiSuggestion.hdr != null" class="text-silver/60">HDR <span class="font-medium text-silver">{{ aiSuggestion.hdr ? $t('pin.hdr_on') : $t('pin.hdr_off') }}</span></span>
                    </div>
                    <div v-if="aiSuggestion.reasoning" class="mt-2 text-xs italic text-silver/60">{{ aiSuggestion.reasoning }}</div>
                    <button
                      type="button"
                      class="mt-3 inline-flex h-7 items-center justify-center rounded-lg bg-accent px-3 text-xs font-medium text-void transition-all duration-200 hover:bg-accent/85"
                      @click="applySuggestion(client)"
                    >
                      {{ $t('pin.apply_suggestion') }}
                    </button>
                  </div>

                  <div class="mt-4 grid gap-4 md:grid-cols-2">
                    <div class="md:col-span-2">
                      <label :for="`display-mode-${client.uuid}`" class="mb-1 block text-sm font-medium text-storm">{{ $t('pin.display_mode_override') }}</label>
                      <input
                        :id="`display-mode-${client.uuid}`"
                        v-model="client.editDisplayMode"
                        autocomplete="off"
                        class="settings-input"
                        placeholder="1920x1080x59.94"
                        @input="validateModeOverride"
                      />
                      <div class="mt-1 text-sm text-storm">
                        {{ $t('pin.display_mode_override_desc') }}
                        <a href="https://github.com/ClassicOldSong/Apollo/wiki/Display-Mode-Override" target="_blank" class="text-ice hover:text-ice/80">
                          {{ $t('_common.learn_more') }}
                        </a>
                      </div>
                    </div>

                    <div>
                      <label class="mb-1 block text-xs font-medium uppercase tracking-eyebrow text-storm">{{ $t('pin.output_name') }}</label>
                      <input
                        v-model="client.editProfile.output_name"
                        type="text"
                        autocomplete="off"
                        class="settings-input text-sm"
                        placeholder="e.g. HDMI-A-1"
                      />
                    </div>
                    <div>
                      <label class="mb-1 block text-xs font-medium uppercase tracking-eyebrow text-storm">{{ $t('pin.color_range_label') }}</label>
                      <select
                        v-model="client.editProfile.color_range"
                        class="settings-input text-sm"
                      >
                        <option :value="0">{{ $t('pin.color_client_default') }}</option>
                        <option :value="1">{{ $t('pin.color_limited') }}</option>
                        <option :value="2">{{ $t('pin.color_full') }}</option>
                      </select>
                    </div>
                    <div>
                      <label class="mb-1 block text-xs font-medium uppercase tracking-eyebrow text-storm">{{ $t('pin.wol_mac_address') }}</label>
                      <input
                        v-model="client.editProfile.mac_address"
                        type="text"
                        autocomplete="off"
                        spellcheck="false"
                        class="settings-input text-sm"
                        placeholder="AA:BB:CC:DD:EE:FF"
                      />
                    </div>
                    <div>
                      <label class="mb-1 block text-xs font-medium uppercase tracking-eyebrow text-storm">{{ $t('pin.enable_hdr') }}</label>
                      <select v-model="client.editProfile.hdr" class="settings-input text-sm">
                        <option :value="null">{{ $t('pin.hdr_auto') }}</option>
                        <option :value="true">{{ $t('pin.hdr_on') }}</option>
                        <option :value="false">{{ $t('pin.hdr_off') }}</option>
                      </select>
                    </div>
                  </div>
                </section>
              </div>

              <details
                v-if="client.editAllowClientCommands"
                class="mt-4 rounded-2xl border border-storm/20 bg-void/40 p-4"
              >
                <summary class="cursor-pointer list-none text-sm font-medium text-silver">
                  {{ $t('pin.client_commands_section') }}
                </summary>

                <div class="mt-4 space-y-5">
                  <div v-for="cmdType in ['do', 'undo']" :key="cmdType" class="flex flex-col">
                    <label class="block text-sm font-medium text-storm mb-1">{{ $t(`pin.client_${cmdType}_cmd`) }}</label>
                    <div class="text-sm text-storm">
                      {{ $t(`pin.client_${cmdType}_cmd_desc`) }}
                      <a href="https://github.com/ClassicOldSong/Apollo/wiki/Client-Commands" target="_blank" class="text-ice hover:text-ice/80">
                        {{ $t('_common.learn_more') }}
                      </a>
                    </div>
                    <table v-if="client[`edit_${cmdType}`].length > 0" class="mt-2 w-full text-left">
                      <thead>
                        <tr class="border-b border-storm">
                          <th class="py-2 text-sm text-storm" style="width: 80%">{{ $t('_common.cmd_val') }}</th>
                          <th v-if="platform === 'windows'" class="py-2 text-sm text-storm" style="min-width: 10em; max-width: 12em;">{{ $t('_common.run_as') }}</th>
                          <th class="py-2" style="min-width: 110px;"></th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-for="(c, i) in client[`edit_${cmdType}`]" :key="`${cmdType}-${i}`" class="border-b border-storm/50">
                          <td class="py-2 pr-2">
                            <input
                              v-model="c.cmd"
                              type="text"
                              autocomplete="off"
                              class="settings-input font-mono text-sm"
                            />
                          </td>
                          <td v-if="platform === 'windows'" class="py-2 pr-2">
                            <div class="flex items-center gap-2">
                              <input :id="`client-${cmdType}-cmd-admin-${i}`" v-model="c.elevated" type="checkbox" class="h-4 w-4 rounded border-storm bg-void text-ice" />
                              <label :for="`client-${cmdType}-cmd-admin-${i}`" class="text-sm text-storm">{{ $t('_common.elevated') }}</label>
                            </div>
                          </td>
                          <td class="py-2">
                            <div class="flex gap-1">
                              <button
                                type="button"
                                class="rounded bg-danger px-2 py-1 text-void transition hover:bg-danger/85"
                                :aria-label="$t('pin.remove_command')"
                                @click="removeCmd(client[`edit_${cmdType}`], i)"
                              >
                                <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                                  <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M19 7l-.867 12.142A2 2 0 0116.138 21H7.862a2 2 0 01-1.995-1.858L5 7m5 4v6m4-6v6m1-10V4a1 1 0 00-1-1h-4a1 1 0 00-1 1v3M4 7h16" />
                                </svg>
                              </button>
                              <button
                                type="button"
                                class="rounded bg-ice/20 px-2 py-1 text-ice transition hover:bg-ice/30"
                                :aria-label="$t('pin.add_command_after')"
                                @click="addCmd(client[`edit_${cmdType}`], i)"
                              >
                                <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                                  <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M12 4v16m8-8H4" />
                                </svg>
                              </button>
                            </div>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                    <button
                      type="button"
                      class="mt-2 self-start rounded-lg bg-ice/20 px-3 py-1 text-sm text-ice transition hover:bg-ice/30"
                      @click="addCmd(client[`edit_${cmdType}`], -1)"
                    >
                      + {{ $t('config.add') }}
                    </button>
                  </div>
                </div>
              </details>
            </div>
            </div>

            <div v-else class="p-5">
              <div class="pairing-client-toolbar flex flex-col gap-4 lg:flex-row lg:items-start lg:justify-between">
                <div class="min-w-0">
                  <div class="flex flex-wrap items-center gap-2">
                    <h3 class="text-lg font-semibold text-silver">
                      {{ clientDisplayName(client) || $t('pin.unpair_single_unknown') }}
                    </h3>
                    <span
                      class="rounded-full border px-2.5 py-1 text-xs font-medium"
                      :class="client.connected
                        ? 'border-success/30 bg-success/10 text-success'
                        : 'border-storm/30 bg-deep/60 text-storm'"
                    >
                      {{ client.connected ? $t('pin.status_connected') : $t('pin.status_offline') }}
                    </span>
                    <span
                      class="rounded-full border px-2.5 py-1 text-xs font-medium"
                      :class="accessToneClass(client.perm)"
                    >
                      {{ accessPresetLabel(client.perm) }}
                    </span>
                    <span
                      v-if="client.temporary_authorization"
                      class="rounded-full border border-warning/30 bg-warning/10 px-2.5 py-1 text-xs font-medium text-warning-bright"
                    >
                      {{ $t('pin.temporary_badge') }}
                    </span>
                    <span
                      class="rounded-full border px-2.5 py-1 text-xs font-medium"
                      :class="clientFamilyToneClass(client)"
                    >
                      {{ clientFamilyLabel(client) }}
                    </span>
                    <span
                      class="rounded-full border px-2.5 py-1 text-xs font-medium"
                      :class="recommendationToneClass(clientRecommendationState(client))"
                    >
                      {{ clientRecommendationState(client).label }}
                    </span>
                  </div>
                  <div v-if="clientAliasName(client)" class="mt-2 text-xs text-storm">
                    {{ $t('pin.saved_as', { name: client.name }) }}
                  </div>
                  <router-link v-if="spacesSummary?.enabled" to="/spaces"
                               class="focus-ring mt-2 inline-block max-w-full break-words rounded py-1 text-xs text-ice hover:underline">
                    {{ spacesSummary.available && !spacesSummary.changing && !spacesSummary.failed
                      ? 'Opens: ' + spaceForClient(client.uuid) : 'Check Space Assignment' }}
                  </router-link>
                  <div class="mt-3 font-mono text-xs text-storm">[ {{ permToStr(client.perm) }} ]</div>
                </div>

                <div class="pairing-client-actions flex flex-wrap items-center gap-2">
                  <button
                    v-if="client.name"
                    type="button"
                    class="rounded-lg bg-success/20 px-2.5 py-2 text-success transition hover:bg-success/30"
                    :disabled="client.wolSending"
                    :aria-label="$t('pin.wol_send')"
                    @click="sendWol(client)"
                  >
                    <svg v-if="!client.wolSending" class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                      <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M13 10V3L4 14h7v7l9-11h-7z" />
                    </svg>
                    <svg v-else class="h-4 w-4 animate-spin" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                      <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M4 4v5h.582m15.356 2A8.001 8.001 0 004.582 9m0 0H9m11 11v-5h-.581m0 0a8.003 8.003 0 01-15.357-2m15.357 2H15" />
                    </svg>
                  </button>
                  <button
                    v-if="client.connected"
                    type="button"
                    class="rounded-lg bg-warning px-2.5 py-2 text-void transition hover:bg-warning/85"
                    :aria-label="$t('pin.disconnect_client')"
                    @click="disconnectClient(client.uuid)"
                  >
                    <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                      <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M13.828 10.172a4 4 0 00-5.656 0l-4 4a4 4 0 105.656 5.656l1.102-1.101m-.758-4.899a4 4 0 005.656 0l4-4a4 4 0 00-5.656-5.656l-1.1 1.1" />
                    </svg>
                  </button>
                  <button
                    type="button"
                    class="rounded-lg bg-ice/20 px-2.5 py-2 text-ice transition hover:bg-ice/30"
                    :aria-label="$t('pin.edit_access')"
                    @click="editClient(client)"
                  >
                    <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                      <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M11 5H6a2 2 0 00-2 2v11a2 2 0 002 2h11a2 2 0 002-2v-5m-1.414-9.414a2 2 0 112.828 2.828L11.828 15H9v-2.828l8.586-8.586z" />
                    </svg>
                  </button>
                  <button
                    type="button"
                    class="rounded-lg bg-danger/20 px-2.5 py-2 text-danger transition hover:bg-danger/30"
                    :aria-label="$t('pin.unpair_single_action')"
                    @click="handleUnpairSingle(client.uuid)"
                  >
                    <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true">
                      <path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M19 7l-.867 12.142A2 2 0 0116.138 21H7.862a2 2 0 01-1.995-1.858L5 7m5 4v6m4-6v6m1-10V4a1 1 0 00-1-1h-4a1 1 0 00-1 1v3M4 7h16" />
                    </svg>
                  </button>
                </div>
              </div>

              <div class="mt-4 grid gap-2 md:grid-cols-2 xl:grid-cols-5">
                <StatTile :label="$t('pin.permissions_summary')" :value="accessPresetLabel(client.perm)" />
                <StatTile :label="$t('pin.display_summary')" :value="clientDisplaySummary(client)" />
                <StatTile :label="$t('pin.client_commands_summary')" :value="clientCommandSummary(client)" />
                <StatTile :label="$t('pin.date_added')" :value="formatClientTimestamp(client.paired_at, undefined, undefined, $t('pin.not_recorded'))" />
                <StatTile :label="$t('pin.last_seen')" :value="formatClientTimestamp(client.last_seen_at, undefined, undefined, $t('pin.not_recorded'))" />
              </div>
            </div>
          </article>
        </div>
      </div>
    </section>

    <section v-if="staleProfileEntries.length > 0" class="section-card overflow-hidden">
      <div class="p-5">
        <div class="flex flex-col gap-4 lg:flex-row lg:items-start lg:justify-between">
          <div class="min-w-0">
            <div class="section-kicker">{{ $t('pin.profile_maintenance') }}</div>
            <h2 class="section-title">{{ $t('pin.stale_aliases_title') }}</h2>
            <p class="mt-2 text-sm text-storm">{{ $t('pin.stale_aliases_copy') }}</p>
          </div>
          <div class="pairing-device-toolbar flex flex-wrap items-center gap-2">
            <span class="meta-pill">{{ $t('pin.stale_count', { count: staleProfileEntries.length }) }}</span>
            <button
              type="button"
              class="focus-ring dashboard-action-button dashboard-action-button-danger"
              :disabled="removingStaleProfiles || staleProfileEntries.length === 0"
              @click="deleteStaleProfiles"
            >
              {{ removingStaleProfiles ? $t('pin.removing_stale') : $t('pin.remove_stale') }}
            </button>
          </div>
        </div>
      </div>

      <div class="border-t border-storm/30 p-5">
        <div class="space-y-3">
          <article
            v-for="entry in staleProfileEntries"
            :key="entry.name"
            class="rounded-2xl border border-storm/20 bg-deep/40 p-4"
          >
            <div class="flex flex-col gap-3 md:flex-row md:items-center md:justify-between">
              <div class="min-w-0">
                <div class="flex flex-wrap items-center gap-2">
                  <h3 class="text-sm font-semibold text-silver">{{ entry.name }}</h3>
                  <span class="meta-pill border-warning/30 bg-warning/10 text-warning-bright">{{ $t('pin.stale_alias_badge') }}</span>
                </div>
                <div class="mt-2 text-sm text-storm">{{ profileSummary(entry.profile) }}</div>
              </div>

              <button
                type="button"
                class="focus-ring dashboard-action-button dashboard-action-button-danger"
                @click="deleteClientProfileEntry(entry.name)"
              >
                {{ $t('pin.remove') }}
              </button>
            </div>
          </article>
        </div>
      </div>
    </section>
    </template>
  </div>
</template>

<script setup>
import { computed, inject, nextTick, onUnmounted, ref, watch } from 'vue'
import { validSnapshot } from '../spaces-access.js'
import { useRoute, useRouter } from 'vue-router'
import Checkbox from '../Checkbox.vue'
import RecordingApprovalToggle from '../components/RecordingApprovalToggle.vue'
import Skeleton from '../components/Skeleton.vue'
import SelectableCard from '../components/SelectableCard.vue'
import StatTile from '../components/StatTile.vue'
import { usePendingPairings } from '../composables/usePendingPairings'
import { useConfigProjection } from '../composables/useConfigProjection'
import { buildClientHostSyncRows } from '../client-host-sync.js'
import { useToast } from '../composables/useToast'
import { useDeviceJoinedToast } from '../composables/useDeviceJoinedToast.js'
import { useAiOptimizer } from '../composables/useAiOptimizer'
import { formatClientTimestamp } from '../client-timestamps'
import { deviceNameLabels } from '../device-names.js'
import { clientFamilyLabel } from '../client-family.js'
import {
  useClients,
  permissionMapping, permissionGroups,
  permissionPresetKey, permissionPresetMask,
  permToStr, checkPermission, isSuppressed
} from '../composables/useClients'

const props = defineProps({ setupMethod: { type: String, default: '' } })
let disposed = false
const { toast: showToast } = useToast()
const { getSuggestion: getAiSuggestion, optimize: aiOptimize, loading: aiLoading } = useAiOptimizer()
const i18n = inject('i18n')
const route = useRoute()
const router = useRouter()
const {
  clients, clientsLoaded, clientsReady, platform, profiles,
  refreshClients, refreshProfiles, saveClient: saveClientAPI,
  saveProfile, deleteProfile, unpairSingle, unpairAll: unpairAllAPI,
  disconnectClient, sendWol: sendWolAPI
} = useClients()
useDeviceJoinedToast(() => clientsReady.value ? clients.value : null, { t: (key, params) => i18n.t(key, params) })

const pairingMethods = [
  { key: 'OTP', titleKey: 'pin.method_nova_qr', descKey: 'pin.method_nova_qr_desc', badgeKey: 'pin.method_recommended', badgeTone: 'recommended' },
  { key: 'TOFU', titleKey: 'pin.method_trusted_network', descKey: 'pin.method_trusted_network_desc', badgeKey: 'pin.method_advanced', badgeTone: 'advanced' },
  { key: 'PIN', titleKey: 'pin.method_manual_pin', descKey: 'pin.method_manual_pin_desc', badgeKey: 'pin.method_fallback', badgeTone: 'advanced' },
]

const permissionPresets = [
  {
    key: 'viewer',
    labelKey: 'pin.viewer_access',
    descriptionKey: 'pin.viewer_access_desc',
    activeClass: 'border-info/40 bg-info/10 text-info-bright',
  },
  {
    key: 'gamepad',
    labelKey: 'pin.gamepad_access',
    descriptionKey: 'pin.gamepad_access_desc',
    activeClass: 'border-warning/40 bg-warning/10 text-warning-bright',
  },
  {
    key: 'game_control',
    labelKey: 'pin.game_control_access',
    descriptionKey: 'pin.game_control_access_desc',
    activeClass: 'border-success/40 bg-success/10 text-success-bright',
    recommended: true,
  },
  {
    key: 'standard',
    labelKey: 'pin.standard_access',
    descriptionKey: 'pin.browse_watch_access_desc',
    activeClass: 'border-ice/40 bg-ice/10 text-ice',
  },
  {
    key: 'full',
    labelKey: 'pin.full_control',
    descriptionKey: 'pin.full_control_desc',
    activeClass: 'border-danger/40 bg-danger/10 text-danger-bright',
  },
]
const pairingPermissionPresets = permissionPresets.filter((preset) => ['gamepad', 'standard', 'game_control', 'full'].includes(preset.key))

let resetOTPTimeout = null
let qrContainer = null
let qrCode = null
let qrCodeLoader = null
let hostInfoCache = null
let hostManuallySet = false
let currentEditingClient = null

// Host truth for the device being edited: GET /api/settings/metadata?client=<uuid>.
// A host without the endpoint answers 404 and the panel says so instead of guessing.
const hostView = useConfigProjection()
const hostViewState = computed(() => {
  if (hostView.loading.value) return 'loading'
  if (!hostView.ok.value) return 'unavailable'
  return 'ready'
})
const hostViewRows = computed(() => (
  hostView.ok.value
    ? buildClientHostSyncRows(hostView.fields.value, i18n.t, { streamDisplay: hostView.streamDisplay.value })
    : []
))
let lastFocusedElement = null

const ensureQRCode = async () => {
  if (window.QRCode) {
    return window.QRCode
  }

  if (!qrCodeLoader) {
    qrCodeLoader = new Promise((resolve, reject) => {
      const script = document.createElement('script')
      script.src = `${import.meta.env.BASE_URL}assets/js/qrcode.min.js`
      script.async = true
      script.dataset.qrcodeLoader = 'true'
      script.onload = () => {
        if (window.QRCode) {
          resolve(window.QRCode)
        } else {
          qrCodeLoader = null
          reject(new Error('QRCode global not found after script load'))
        }
      }
      script.onerror = () => {
        qrCodeLoader = null
        reject(new Error('Failed to load QRCode script'))
      }
      document.body.appendChild(script)
    })
  }

  return qrCodeLoader
}

const initQR = async () => {
  if (!qrContainer) {
    qrContainer = document.createElement('div')
    qrContainer.className = 'mb-2 rounded bg-white p-2'
  }

  if (!qrCode) {
    const QRCodeCtor = await ensureQRCode()
    qrCode = new QRCodeCtor(qrContainer)
  }
}

const updateQR = async (url) => {
  await initQR()
  if (!qrCode) return
  qrCode.clear()
  qrCode.makeCode(url)
  const refContainer = document.querySelector('#qrRef')
  if (refContainer) refContainer.appendChild(qrContainer)
}

const saveHostCacheFn = (addr, port, manual) => {
  hostInfoCache = { hostAddr: addr, hostPort: port }
  if (manual) {
    sessionStorage.setItem('hostInfo', JSON.stringify(hostInfoCache))
    hostManuallySet = true
  }
}

const cmdTpl = { cmd: '', elevated: 'false' }

const aiSuggestion = ref(null)
const aiSuggestionFor = ref(null)
const recommendationSuggestions = ref({})

// Same-named devices, such as two builds of Nova on one handheld, are told apart by when they paired.
const clientNameLabels = computed(() => deviceNameLabels(clients.value, { t: (key, params) => i18n.t(key, params) }))
function clientDisplayName(client) {
  return clientNameLabels.value.get(client?.uuid) || client?.friendly_name || client?.name || ''
}

function clientAliasName(client) {
  if (!client?.friendly_name || !client?.name || client.friendly_name === client.name) {
    return ''
  }
  return client.name
}

function clientFamilyToneClass(client) {
  return client?.client_family === 'nova'
    ? 'border-accent/30 bg-accent/10 text-accent-bright'
    : 'border-storm/30 bg-deep/60 text-storm'
}

function hasSuggestionField(suggestion, field) {
  return Object.prototype.hasOwnProperty.call(suggestion || {}, field)
}

function suggestionForClient(client) {
  return recommendationSuggestions.value[client.uuid] || null
}

function clientRecommendationState(client) {
  const suggestion = suggestionForClient(client)
  if (!suggestion || !suggestion.status) {
    return { label: i18n.t('pin.recommendation_none'), tone: 'neutral' }
  }

  const recognizedDevice = suggestion.confidence !== 'low' ||
    !String(suggestion.reasoning || '').startsWith('Unknown device')

  if (!recognizedDevice) {
    return { label: i18n.t('pin.recommendation_none'), tone: 'neutral' }
  }

  const profile = profiles.value[client.name] || {}
  const expectedDisplayMode = hasSuggestionField(suggestion, 'display_mode') ? (suggestion.display_mode || '') : ''
  const expectedHdr = hasSuggestionField(suggestion, 'hdr') ? Boolean(suggestion.hdr) : Boolean(profile.hdr)
  const expectedColorRange = hasSuggestionField(suggestion, 'color_range') ? Number(suggestion.color_range) : 0

  const matched =
    (client.display_mode || '') === expectedDisplayMode &&
    Boolean(profile.hdr) === expectedHdr &&
    Number(profile.color_range || 0) === expectedColorRange
  const aiSource = typeof suggestion.source === 'string' && suggestion.source.startsWith('ai')
  if (matched) {
    return { label: aiSource ? i18n.t('pin.recommendation_ai_matched') : i18n.t('pin.recommendation_recommended'), tone: 'good' }
  }

  return { label: aiSource ? i18n.t('pin.recommendation_ai_available') : i18n.t('pin.recommendation_custom'), tone: 'warn' }
}

function recommendationToneClass(state) {
  switch (state?.tone) {
    case 'good':
      return 'border-success/30 bg-success/10 text-success'
    case 'warn':
      return 'border-warning/30 bg-warning/10 text-warning-bright'
    default:
      return 'border-storm/30 bg-deep/60 text-storm'
  }
}

async function refreshRecommendationSuggestions() {
  if (!clients.value.length) {
    recommendationSuggestions.value = {}
    return
  }

  const nextSuggestions = {}
  await Promise.all(clients.value.map(async (client) => {
    try {
      const suggestion = await getAiSuggestion(client.name)
      if (suggestion?.status) {
        nextSuggestions[client.uuid] = suggestion
      }
    } catch (e) {
      console.error('Failed to load client recommendation:', e)
    }
  }))
  recommendationSuggestions.value = nextSuggestions
}

async function fetchAiSuggestion(client) {
  const name = client.editName || client.name
  if (!name) {
    showToast(i18n.t('pin.ai_name_required'), 'error')
    return
  }
  aiSuggestionFor.value = name
  aiSuggestion.value = null

  const suggestion = await getAiSuggestion(name)
  if (suggestion && suggestion.status) {
    aiSuggestion.value = suggestion
  } else {
    const result = await aiOptimize(name)
    if (result && result.status) {
      aiSuggestion.value = result
    } else {
      showToast(i18n.t('pin.ai_no_suggestion'), 'info')
      aiSuggestionFor.value = null
    }
  }
}

function applySuggestion(client) {
  if (!aiSuggestion.value) return
  const suggestion = aiSuggestion.value
  if (suggestion.display_mode) client.editDisplayMode = suggestion.display_mode
  if (suggestion.color_range != null) client.editProfile.color_range = suggestion.color_range
  if (suggestion.hdr != null) client.editProfile.hdr = suggestion.hdr
  showToast(i18n.t('pin.ai_applied'), 'success')
  aiSuggestion.value = null
  aiSuggestionFor.value = null
}

function dismissSuggestion() {
  aiSuggestion.value = null
  aiSuggestionFor.value = null
}

const editingHost = ref(false)
const currentTab = ref(props.setupMethod === 'PIN' ? 'PIN' : 'OTP')
const otp = ref('')
const passphrase = ref('')
const otpMessage = ref('')
const otpStatus = ref('warning')
const deviceName = ref('')
const hostAddr = ref('')
const hostPort = ref('')
const hostName = ref('')
const draftHostAddr = ref('')
const draftHostPort = ref('')
const showApplyMessage = ref(false)
const unpairAllPressed = ref(false)
const unpairAllStatus = ref(null)
const tofuSubnets = ref([])
const pinCode = ref('')
const pinDeviceName = ref('')
const pinMessage = ref('')
const pinStatus = ref('error')
const selectedAccessPreset = ref('game_control')
const temporaryAuthorization = ref(false)
const otpConfigurationLocked = computed(() => (
  currentTab.value === 'OTP' && otpStatus.value === 'success' && Boolean(otp.value)
))

function resetState() {
  editingHost.value = false
  otp.value = ''
  passphrase.value = ''
  otpMessage.value = ''
  otpStatus.value = 'warning'
  deviceName.value = ''
  hostAddr.value = ''
  hostPort.value = ''
  hostName.value = ''
  pinCode.value = ''
  pinDeviceName.value = ''
  pinMessage.value = ''
  pinStatus.value = 'error'
  temporaryAuthorization.value = false
  showApplyMessage.value = false
  unpairAllPressed.value = false
  unpairAllStatus.value = null
}

const deepLink = computed(() => {
  return encodeURI(`art://${hostAddr.value}:${hostPort.value}?pin=${otp.value}&passphrase=${passphrase.value}&name=${hostName.value}`)
})

const canSaveHost = computed(() => {
  const port = Number(draftHostPort.value)
  return Boolean(draftHostAddr.value.trim()) && Number.isInteger(port) && port > 0 && port <= 65535
})

const pairedCount = computed(() => clients.value.length)
const connectedCount = computed(() => clients.value.filter((client) => client.connected).length)
const removingStaleProfiles = ref(false)
const profileEntries = computed(() => {
  const linkedClientNames = new Set(clients.value.map((client) => client.name).filter(Boolean))
  return Object.entries(profiles.value || {})
    .map(([name, profile]) => ({
      name,
      profile: profile || {},
      linked: linkedClientNames.has(name),
    }))
    .sort((left, right) => left.name.localeCompare(right.name))
})
const staleProfileEntries = computed(() => profileEntries.value.filter((entry) => !entry.linked))
const activePairingMethod = computed(() =>
  pairingMethods.find((method) => method.key === currentTab.value) || pairingMethods[0]
)
const activePairingMethodLabel = computed(() => i18n.t(activePairingMethod.value.titleKey))
const selectedPairingAccessLabel = computed(() => {
  const preset = permissionPresets.find((item) => item.key === selectedAccessPreset.value)
  return i18n.t(preset?.labelKey || 'pin.game_control_access')
})
const activePairingSummary = computed(() => {
  if (currentTab.value === 'TOFU') {
    return 'Fast on a trusted LAN, but only appropriate when you fully control the network boundary.'
  }
  if (currentTab.value === 'PIN') {
    return 'Use the client PIN when you need a direct, explicit approval path.'
  }
  return 'Best default for Nova: generate one passphrase, then scan the QR code or open the deep link.'
})

function resolvePairingMethod(value) {
  const normalized = (value || '').replace(/^#/, '').trim().toUpperCase()
  return pairingMethods.some((method) => method.key === normalized) ? normalized : 'OTP'
}

function resolveTabFromQuery(method) {
  const normalized = Array.isArray(method) ? method[0] : method
  return resolvePairingMethod(normalized)
}

function switchTab(tab) {
  resetState()
  currentTab.value = tab
  hostInfoCache = null
  clearTimeout(resetOTPTimeout)
  if (route.query.method !== tab) {
    router.replace({
      path: route.path,
      query: { ...route.query, method: tab },
    })
  }
}

function editHost() {
  editingHost.value = !editingHost.value
  if (editingHost.value) {
    draftHostAddr.value = hostAddr.value || ''
    draftHostPort.value = String(hostPort.value || '')
  }
}

async function saveHost() {
  if (!canSaveHost.value || !otp.value) return
  hostAddr.value = draftHostAddr.value.trim()
  hostPort.value = Number(draftHostPort.value)
  editingHost.value = false
  await nextTick()
  await updateQR(deepLink.value)
  saveHostCacheFn(hostAddr.value, hostPort.value, true)
}

const { pendingPairings, selectedPairingId, pairingListError, refreshPairings } = usePendingPairings(
  computed(() => currentTab.value === 'PIN')
)
const pinSubmitting = ref(false)

async function registerDevice() {
  const pairingId = selectedPairingId.value
  if (!pairingId || pinSubmitting.value) return
  pinMessage.value = ''
  pinSubmitting.value = true
  try {
    const response = await fetch('./api/pin', {
      credentials: 'include',
      headers: { 'Content-Type': 'application/json' },
      method: 'POST',
      body: JSON.stringify({
        pairing_id: pairingId,
        pin: pinCode.value,
        name: pinDeviceName.value,
        access_preset: selectedAccessPreset.value,
        temporary_authorization: temporaryAuthorization.value,
      })
    })
    const result = await response.json()
    if (!response.ok || result.status !== true) throw new Error(i18n.t('pin.pending_approval_failed'))
    pinStatus.value = 'success'
    pinMessage.value = i18n.t('pin.pair_success_access_applied', { access: selectedPairingAccessLabel.value })
    pinCode.value = ''
    pinDeviceName.value = ''
    if (selectedPairingId.value === pairingId) selectedPairingId.value = ''
    setTimeout(() => refreshClients(), 1000)
    showToast(pinMessage.value, 'success')
  } catch (error) {
    pinStatus.value = 'error'
    pinMessage.value = error.message
  } finally {
    pinSubmitting.value = false
    await refreshPairings()
  }
}

async function cancelSelectedPairing() {
  const pairingId = selectedPairingId.value
  if (!pairingId || pinSubmitting.value) return
  pinSubmitting.value = true
  try {
    const response = await fetch('./api/pin', {
      credentials: 'include',
      headers: { 'Content-Type': 'application/json' },
      method: 'DELETE',
      body: JSON.stringify({ pairing_id: pairingId }),
    })
    const result = await response.json()
    if (!response.ok || result.status !== true) throw new Error(i18n.t('pin.pending_already_handled'))
    pinStatus.value = 'success'
    pinMessage.value = i18n.t('pin.pending_cancelled')
    if (selectedPairingId.value === pairingId) selectedPairingId.value = ''
  } catch (error) {
    pinStatus.value = 'error'
    pinMessage.value = error.message
  } finally {
    pinSubmitting.value = false
    await refreshPairings()
  }
}

async function requestOTP() {
  if (editingHost.value) return
  fetch('./api/otp', {
    credentials: 'include',
    headers: { 'Content-Type': 'application/json' },
    method: 'POST',
    body: JSON.stringify({
      passphrase: passphrase.value,
      deviceName: deviceName.value,
      access_preset: selectedAccessPreset.value,
      temporary_authorization: temporaryAuthorization.value,
    })
  })
    .then(resp => resp.json())
    .then(async resp => {
      if (disposed) return
      if (!resp.status) {
        otpMessage.value = resp.message
        otpStatus.value = 'danger'
        return
      }
      otp.value = resp.otp
      hostName.value = resp.name
      otpStatus.value = 'success'
      otpMessage.value = i18n.t('pin.otp_success_access', { access: selectedPairingAccessLabel.value })

      const isLocalHost = ['localhost', '127.0.0.1', '[::1]'].includes(location.hostname)

      if (hostManuallySet && hostInfoCache) {
        hostAddr.value = hostInfoCache.hostAddr
        hostPort.value = hostInfoCache.hostPort
      } else {
        hostAddr.value = resp.ip
        hostPort.value = parseInt(location.port, 10) - 1
        if (!isLocalHost) {
          hostAddr.value = location.hostname
        }
        saveHostCacheFn(hostAddr.value, hostPort.value)
      }

      if (resetOTPTimeout !== null) clearTimeout(resetOTPTimeout)
      resetOTPTimeout = setTimeout(() => {
        resetState()
        otpMessage.value = i18n.t('pin.otp_expired_msg')
        resetOTPTimeout = null
      }, 3 * 60 * 1000)
      if (hostAddr.value) {
        await nextTick()
        await updateQR(deepLink.value)
        if (!isLocalHost && !props.setupMethod) {
          setTimeout(() => {
            if (window.confirm(i18n.t('pin.otp_pair_now'))) {
              window.open(deepLink.value)
            }
          }, 0)
        }
      }
    })
    .catch(() => {
      otpStatus.value = 'danger'
      otpMessage.value = i18n.t('pin.otp_request_failed')
    })
}

function clickedApplyBanner() {
  showApplyMessage.value = false
}

function addCmd(arr, idx) {
  const newCmd = Object.assign({}, cmdTpl)
  if (idx < 0) {
    arr.push(newCmd)
  } else {
    arr.splice(idx + 1, 0, newCmd)
  }
}

function removeCmd(arr, idx) {
  arr.splice(idx, 1)
}

function accessPresetLabel(perm) {
  switch (permissionPresetKey(perm)) {
    case 'full':
      return i18n.t('pin.full_control')
    case 'game_control':
      return i18n.t('pin.game_control_access')
    case 'standard':
      return i18n.t('pin.standard_access')
    case 'gamepad':
      return i18n.t('pin.gamepad_access')
    case 'viewer':
      return i18n.t('pin.viewer_access')
    default:
      return i18n.t('pin.custom_access')
  }
}

function accessToneClass(perm) {
  switch (permissionPresetKey(perm)) {
    case 'full':
      return 'border-danger/30 bg-danger/10 text-danger-bright'
    case 'game_control':
      return 'border-success/30 bg-success/10 text-success-bright'
    case 'standard':
      return 'border-ice/30 bg-ice/10 text-ice'
    case 'gamepad':
      return 'border-warning/30 bg-warning/10 text-warning-bright'
    case 'viewer':
      return 'border-info/30 bg-info/10 text-info-bright'
    default:
      return 'border-storm/30 bg-deep/60 text-storm'
  }
}

function applyPermissionPreset(client, preset) {
  const nextPerm = permissionPresetMask(preset)
  if (nextPerm !== null) client.editPerm = nextPerm
}

function colorRangeLabel(colorRange) {
  if (colorRange === 2) return i18n.t('pin.color_full')
  if (colorRange === 1) return i18n.t('pin.color_limited')
  return i18n.t('pin.color_client_default')
}

function clientDisplaySummary(client) {
  const profile = profiles.value[client.name] || {}
  const parts = []
  if (client.display_mode) parts.push(client.display_mode)
  if (profile.output_name) parts.push(profile.output_name)
  if (profile.hdr) parts.push('HDR')
  if (profile.color_range === 1 || profile.color_range === 2) parts.push(colorRangeLabel(profile.color_range))
  return parts.length > 0 ? parts.join(' · ') : i18n.t('pin.display_summary_auto')
}

function clientCommandSummary(client) {
  return client.allow_client_commands ? i18n.t('pin.commands_enabled') : i18n.t('pin.commands_disabled')
}

function profileSummary(profile) {
  const parts = []
  if (profile.output_name) parts.push(profile.output_name)
  if (profile.hdr) parts.push('HDR')
  if (profile.color_range === 1 || profile.color_range === 2) parts.push(colorRangeLabel(profile.color_range))
  if (profile.mac_address) parts.push('WoL')
  return parts.length > 0 ? parts.join(' · ') : i18n.t('pin.default_behavior')
}

function editClient(client) {
  if (currentEditingClient) {
    cancelEdit(currentEditingClient)
  }
  lastFocusedElement = document.activeElement
  client.editing = true
  client.editPerm = client.perm
  client.editName = client.name
  client.editAllowClientCommands = client.allow_client_commands
  client.editEnableLegacyOrdering = client.enable_legacy_ordering
  client.editAlwaysUseVirtualDisplay = client.always_use_virtual_display
  client.editCloseDesktopSteam = client.close_desktop_steam
  client.editTemporaryAuthorization = client.temporary_authorization
  client.editRecordingAuthorized = client.recording_authorized === true
  client.editDisplayMode = client.display_mode
  client.edit_do = JSON.parse(JSON.stringify(client.do || []))
  client.edit_undo = JSON.parse(JSON.stringify(client.undo || []))
  const profile = profiles.value[client.name] || {}
  client.editProfile = {
    output_name: profile.output_name || '',
    color_range: profile.color_range || 0,
    hdr: profile.hdr ?? null,
    mac_address: profile.mac_address || ''
  }
  currentEditingClient = client
  hostView.load(client.uuid)
  nextTick(() => {
    document.getElementById(`client-name-${client.uuid}`)?.focus()
  })
}

function cancelEdit(client) {
  currentEditingClient = null
  client.editing = false
  client.editPerm = client.perm
  client.editName = client.name
  client.editDisplayMode = client.display_mode
  client.editAllowClientCommands = client.allow_client_commands
  client.editEnableLegacyOrdering = client.enable_legacy_ordering
  client.editAlwaysUseVirtualDisplay = client.always_use_virtual_display
  client.editCloseDesktopSteam = client.close_desktop_steam
  client.editTemporaryAuthorization = client.temporary_authorization
  client.editRecordingAuthorized = client.recording_authorized === true
  dismissSuggestion()
  nextTick(() => {
    lastFocusedElement?.focus?.()
  })
}

function saveClient(client) {
  const profileData = client.editProfile
  saveClientAPI(client)
    .then(() => {
      client.editing = false
      currentEditingClient = null
      if (profileData) {
        saveProfile(client.editName || client.name, profileData)
          .catch(err => showToast(`${i18n.t('pin.save_client_error')} ${err.message || err}`, 'error'))
      }
      nextTick(() => {
        lastFocusedElement?.focus?.()
      })
    })
    .catch(err => {
      client.editing = true
      currentEditingClient = client
      showToast(`${i18n.t('pin.save_client_error')} ${err.message || err}`, 'error')
    })
}

function togglePermission(client, permission) {
  client.editPerm ^= permissionMapping[permission]
}

function validateModeOverride(event) {
  const value = event.target.value.trim()
  if (value && !value.match(/^\d+x\d+x\d+(\.\d+)?$/)) {
    event.target.setCustomValidity(i18n.t('pin.display_mode_override_error'))
  } else {
    event.target.setCustomValidity('')
  }
  event.target.reportValidity()
}

function sendWol(client) {
  sendWolAPI(client)
    .then(resp => {
      if (resp?.status) showToast(i18n.t('pin.wol_success'), 'success')
      else showToast(i18n.t('pin.wol_error') + (resp?.error ? ` ${resp.error}` : ''), 'error')
    })
    .catch(() => showToast(i18n.t('pin.wol_error'), 'error'))
}

function unpairAll() {
  if (!window.confirm(i18n.t('pin.unpair_all_confirm'))) return
  unpairAllPressed.value = true
  unpairAllAPI()
    .then(() => {
      unpairAllPressed.value = false
      unpairAllStatus.value = true
      setTimeout(() => { unpairAllStatus.value = null }, 5000)
    })
    .catch(() => {
      unpairAllPressed.value = false
      unpairAllStatus.value = false
      setTimeout(() => { unpairAllStatus.value = null }, 5000)
    })
}

function handleUnpairSingle(uuid) {
  if (!window.confirm(i18n.t('pin.unpair_single_confirm'))) return
  unpairSingle(uuid)
    .then(() => { showApplyMessage.value = true })
    .catch(() => showToast(i18n.t('pin.unpair_all_error'), 'error'))
}

async function deleteClientProfileEntry(name) {
  if (!window.confirm(`Remove the saved client profile for "${name}"?`)) return
  try {
    await deleteProfile(name)
    showToast(`Removed client profile "${name}"`, 'success')
  } catch {
    showToast(`Failed to remove client profile "${name}"`, 'error')
  }
}

async function deleteStaleProfiles() {
  if (staleProfileEntries.value.length === 0) return
  if (!window.confirm(`Remove ${staleProfileEntries.value.length} stale client profile aliases?`)) return

  removingStaleProfiles.value = true
  try {
    for (const entry of staleProfileEntries.value) {
      await deleteProfile(entry.name)
    }
    showToast(i18n.t('pin.stale_removed'), 'success')
  } catch {
    showToast(i18n.t('pin.stale_remove_failed'), 'error')
  } finally {
    removingStaleProfiles.value = false
  }
}

hostInfoCache = JSON.parse(sessionStorage.getItem('hostInfo'))
hostManuallySet = false
if (hostInfoCache) hostManuallySet = true

watch(
  () => props.setupMethod || route.query.method,
  (method) => {
    const nextTab = resolveTabFromQuery(method)
    if (nextTab !== currentTab.value) {
      resetState()
      currentTab.value = nextTab
      hostInfoCache = null
      clearTimeout(resetOTPTimeout)
    }
  },
  { immediate: true },
)

watch(
  () => clients.value.map((client) => `${client.uuid}:${client.name}`).join('|'),
  () => { if (!props.setupMethod) refreshRecommendationSuggestions() },
  { immediate: true },
)

const spacesSummary = ref(null)
function spaceForClient(id) {
  return spacesSummary.value?.profiles.find(space => space.clients.includes(id))?.name || 'This PC’s Desktop and Apps'
}
async function refreshSpaceSummary() {
  try {
    const response = await fetch('./api/multiseat/profiles', { credentials: 'include', cache: 'no-store' })
    const next = await response.json()
    spacesSummary.value = response.ok && validSnapshot(next) ? next : null
  } catch { spacesSummary.value = null }
}
/**
 * Connected or Offline is liveness, and it was asked once when the page opened and never again.
 * A device that started streaming after that read Offline until someone reloaded, which is exactly
 * how it is read: as a claim about now.
 *
 * Not while a device is being edited. The list is rebuilt wholesale from the response with editing
 * false, so refreshing under an open panel would close it and throw away everything typed into it,
 * which is a worse bug than the one this fixes.
 *
 * Not while the tab is hidden either, because nobody is reading a badge they cannot see.
 */
const LIVENESS_POLL_MS = 5000
let livenessTimer = null

function livenessPollIsWelcome() {
  if (typeof document !== 'undefined' && document.visibilityState === 'hidden') return false
  return !clients.value.some(client => client.editing)
}

function stopLivenessPoll() {
  if (livenessTimer !== null) {
    clearInterval(livenessTimer)
    livenessTimer = null
  }
}

function startLivenessPoll() {
  stopLivenessPoll()
  livenessTimer = setInterval(() => {
    if (livenessPollIsWelcome()) refreshClients()
  }, LIVENESS_POLL_MS)
}

onUnmounted(() => { disposed = true; clearTimeout(resetOTPTimeout); stopLivenessPoll() })

if (!props.setupMethod) {
  refreshSpaceSummary()
  refreshProfiles()
}
refreshClients()
startLivenessPoll()

fetch('./api/config', { credentials: 'include' })
  .then(r => r.json())
  .then(cfg => {
    if (typeof cfg.trusted_subnets === 'string' && cfg.trusted_subnets) {
      try {
        const parsed = JSON.parse(cfg.trusted_subnets)
        tofuSubnets.value = Array.isArray(parsed) ? parsed : cfg.trusted_subnets.split(/[\n,]+/).map(s => s.trim()).filter(Boolean)
      } catch {
        tofuSubnets.value = cfg.trusted_subnets.split(/[\n,]+/).map(s => s.trim()).filter(Boolean)
      }
    }
  })
  .catch(() => {})
</script>

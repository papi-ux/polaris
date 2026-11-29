<template>
  <div class="page-shell pb-2">
    <section class="page-header troubleshooting-page-header">
      <div class="page-heading">
        <h1 class="page-title">{{ $t('navbar.troubleshoot') }}</h1>
        <p class="page-subtitle">{{ $t('troubleshooting.overview') }}</p>
      </div>
      <div class="page-meta">
        <span v-if="platform" class="meta-pill">
          {{ platform }}
        </span>
        <span v-if="version" class="meta-pill">
          v{{ version }}
        </span>
      </div>
    </section>

    <section
      v-if="previousRunBanner"
      class="section-card space-y-3"
      :class="previousRunBanner.crashed ? 'border-danger/30' : 'border-warning/25'"
      data-previous-run-banner
      :data-previous-run-outcome="previousRunBanner.crashed ? 'crashed' : 'unclean'"
    >
      <div class="troubleshooting-action-row flex flex-col gap-3 lg:flex-row lg:items-start lg:justify-between">
        <div>
          <div class="section-kicker">{{ $t('troubleshooting.previous_run') }}</div>
          <h2 class="section-title">{{ previousRunBanner.title }}</h2>
          <p class="section-copy">{{ previousRunBanner.summary }}</p>
          <p v-if="previousRunBanner.startedAt" class="mt-1 text-xs text-storm">
            {{ $t('troubleshooting.previous_run_started') }} {{ previousRunBanner.startedAt }}
          </p>
        </div>
        <div class="flex flex-shrink-0 flex-col gap-2 sm:flex-row">
          <button
            class="focus-ring troubleshooting-action-button"
            :class="previousRunBanner.crashed ? 'troubleshooting-action-button-primary' : 'troubleshooting-action-button-secondary'"
            :disabled="generatingIssueDraft"
            @click="openPrefilledIssue"
          >
            {{ $t('troubleshooting.report_problem') }}
          </button>
          <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-secondary" @click="dismissCrashBanner">
            {{ $t('troubleshooting.previous_run_dismiss') }}
          </button>
        </div>
      </div>
    </section>

    <section class="section-card space-y-4" data-fix-my-stream>
      <div class="troubleshooting-action-row flex flex-col gap-3 lg:flex-row lg:items-start lg:justify-between">
        <div>
          <div class="section-kicker">{{ $t('troubleshooting.fix_my_stream_mode') }}</div>
          <h2 class="section-title">{{ $t('troubleshooting.fix_my_stream') }}</h2>
          <p class="section-copy">
            {{ $t('troubleshooting.fix_my_stream_desc') }}
            <a href="https://papi-ux.com/docs/doctor/" target="_blank" rel="noopener" class="focus-ring text-ice hover:underline">{{ $t('troubleshooting.fix_my_stream_docs_link') }}</a>
          </p>
        </div>
        <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-primary" :disabled="downloadingSupportBundle" @click="downloadSupportBundle">
          {{ $t('troubleshooting.export_anonymized_diagnostics') }}
        </button>
      </div>
      <div
        class="surface-subtle border border-storm/20"
        :class="doctorDiagnosisIdle ? 'doctor-diagnosis-idle p-3' : 'p-4'"
        data-doctor-diagnosis
      >
        <div class="section-kicker">{{ $t('troubleshooting.doctor_plain_diagnosis') }}</div>
        <h3 class="mt-1 text-lg font-semibold text-silver">{{ doctorPlainDiagnosis.title }}</h3>
        <p class="mt-2 text-sm leading-relaxed text-storm">{{ doctorPlainDiagnosis.detail }}</p>
        <p class="mt-3 text-xs leading-relaxed text-ice">{{ doctorPlainDiagnosis.action }}</p>
        <details v-if="!doctorDiagnosisIdle" class="mt-4 rounded-xl border border-storm/20 bg-deep/35 p-3">
          <summary class="cursor-pointer text-sm font-medium text-silver">{{ $t('troubleshooting.advanced_diagnostics') }}</summary>
          <div class="mt-3 grid gap-2 sm:grid-cols-2">
            <StatTile v-for="item in doctorAdvancedItems" :key="item.label" :label="item.label" :value="item.value" />
          </div>
        </details>
        <div v-if="!doctorDiagnosisIdle" class="mt-4 rounded-xl border border-info/20 bg-info/10 p-3" data-ai-doctor-explanation :data-ai-readiness="aiReadiness.state">
          <div class="troubleshooting-action-row flex flex-col gap-3 lg:flex-row lg:items-start lg:justify-between">
            <div>
              <div class="text-[11px] font-semibold uppercase tracking-eyebrow text-info-bright">{{ $t('troubleshooting.ai_doctor_explanation') }}</div>
              <p class="mt-1 text-xs leading-relaxed text-info-bright">{{ aiReadinessText }}</p>
              <p class="mt-1 text-xs leading-relaxed text-storm">
                {{ $t('troubleshooting.ai_doctor_scope') }}
                <a href="https://papi-ux.com/docs/doctor/#optional-ai-explanation" target="_blank" rel="noopener" class="focus-ring text-ice hover:underline">{{ $t('troubleshooting.ai_doctor_docs_link') }}</a>
              </p>
              <p class="mt-2 text-[11px] leading-relaxed text-storm">{{ aiDoctorCategoriesText }}</p>
            </div>
            <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-secondary" :disabled="requestingAiDoctorExplanation" @click="requestAiDoctorExplanation">
              {{ requestingAiDoctorExplanation ? $t('troubleshooting.ai_doctor_explanation_pending') : $t('troubleshooting.ai_doctor_explanation_button') }}
            </button>
          </div>
          <div v-if="aiDoctorExplanation" class="mt-3 rounded-lg border border-storm/15 bg-void/40 p-3 text-sm text-silver">
            <div class="font-semibold">{{ aiDoctorExplanation.likely_cause }}</div>
            <ul class="mt-2 list-disc space-y-1 pl-5 text-storm">
              <li v-for="item in aiDoctorExplanation.evidence" :key="item">{{ item }}</li>
            </ul>
            <div class="mt-3 text-xs uppercase tracking-eyebrow text-ice">{{ $t('troubleshooting.ai_doctor_try_first') }}</div>
            <ul class="mt-1 list-disc space-y-1 pl-5 text-storm">
              <li v-for="item in aiDoctorExplanation.try_first" :key="item">{{ item }}</li>
            </ul>
            <details class="mt-3">
              <summary class="cursor-pointer text-xs font-medium text-silver">{{ $t('troubleshooting.advanced_diagnostics') }}</summary>
              <p class="mt-2 text-xs leading-relaxed text-storm">{{ aiDoctorExplanation.advanced_detail }}</p>
              <p class="mt-2 text-[11px] text-ice">{{ $t('troubleshooting.ai_doctor_no_actions') }} · {{ aiDoctorExplanation.confidence }}</p>
            </details>
          </div>
        </div>
      </div>
      <div v-if="encoderFallback" class="surface-subtle border p-4" :class="statusTone('warning').card" data-doctor-encoder-fallback>
        <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
          <div class="text-sm font-semibold text-silver">{{ encoderFallback.title }}</div>
          <span class="rounded-full px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow" :class="statusTone('warning').badge">
            {{ fixMyStreamStatusLabel('warning') }}
          </span>
        </div>
        <p class="mt-2 text-sm leading-relaxed text-storm">{{ encoderFallback.detail }}</p>
        <p class="mt-3 text-xs leading-relaxed text-ice">{{ encoderFallback.action }}</p>
        <p v-if="encoderFallback.evidence" class="mt-2 text-xs leading-relaxed text-storm">{{ $t('troubleshooting.doctor_selection_reason') }}: {{ encoderFallback.evidence }}</p>
      </div>
      <div v-if="visibleChecklist.length" class="grid gap-3 md:grid-cols-2 xl:grid-cols-3" data-doctor-checklist>
        <div
          v-for="item in visibleChecklist"
          :key="item.key"
          class="surface-subtle border p-4"
          :class="statusTone(item.status).card"
          data-readonly
        >
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <div class="text-sm font-semibold text-silver">{{ reportCheckHeading(item) }}</div>
            <span class="rounded-full px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow" :class="statusTone(item.status).badge">
              {{ fixMyStreamStatusLabel(item.status) }}
            </span>
          </div>
          <p class="mt-2 text-sm leading-relaxed text-storm">{{ item.detail }}</p>
          <p class="mt-3 text-xs leading-relaxed text-ice">{{ item.action }}</p>
        </div>
      </div>
    </section>

    <StreamPacingReadout v-if="streamStats?.streaming" :stats="streamStats" :connected="streamStatsConnected" :observed-at="streamStatsReceivedAt" />
    <TailscaleConnectionReadout :stats="streamStats" />

    <SpacesDiagnostics v-if="platform === 'linux'" />

    <section class="section-card space-y-4" data-support-self-tests>
      <div class="troubleshooting-action-row flex flex-col gap-3 lg:flex-row lg:items-start lg:justify-between">
        <div>
          <div class="section-kicker">{{ $t('troubleshooting.self_tests_kicker') }}</div>
          <h2 class="section-title">{{ $t('troubleshooting.self_tests_title') }}</h2>
          <p class="section-copy">
            {{ $t('troubleshooting.self_tests_desc') }}
            <a href="https://papi-ux.com/docs/troubleshooting/#built-in-self-tests" target="_blank" rel="noopener" class="focus-ring text-ice hover:underline">{{ $t('troubleshooting.self_tests_docs_link') }}</a>
          </p>
        </div>
        <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-secondary" @click="copySupportSelfTests">
          {{ $t('troubleshooting.self_tests_copy') }}
        </button>
      </div>

      <div class="troubleshooting-card-grid grid gap-3">
        <div class="surface-subtle border p-4" :class="statusTone(networkPathReport.status).card" data-readonly>
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <div class="text-sm font-semibold text-silver">{{ $t('troubleshooting.network_path_tester') }}</div>
            <span class="rounded-full px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow" :class="statusTone(networkPathReport.status).badge">{{ statusTone(networkPathReport.status).label }}</span>
          </div>
          <p class="mt-2 text-sm leading-relaxed text-storm">{{ networkPathReport.summary }}</p>
          <p class="mt-3 text-xs leading-relaxed text-ice">{{ networkPathReport.recommendedBitrateKbps == null ? $t('troubleshooting.network_path_ceiling_unavailable') : $t('troubleshooting.network_path_ceiling', { kbps: networkPathReport.recommendedBitrateKbps }) }}</p>
          <details class="mt-3 text-xs text-storm">
            <summary class="cursor-pointer text-ice">{{ $t('troubleshooting.advanced_evidence') }}</summary>
            <div class="mt-2 space-y-2">
              <div v-for="check in networkPathReport.checks" :key="check.key" class="rounded-lg border border-storm/15 bg-void/40 px-3 py-2">
                <div class="font-medium text-silver">{{ reportCheckHeading(check) }} · {{ statusTone(check.status).label }}</div>
                <div>{{ check.detail }}</div>
                <div class="mt-1 text-ice">{{ check.action }}</div>
              </div>
              <pre v-if="networkPathReport.nativeEvidenceText" class="whitespace-pre-wrap rounded-lg border border-storm/15 bg-void/50 p-3">{{ networkPathReport.nativeEvidenceText }}</pre>
            </div>
          </details>
        </div>

        <div class="surface-subtle border p-4" :class="statusTone(controllerInputReport.status).card">
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <div class="text-sm font-semibold text-silver">{{ $t('troubleshooting.controller_tester') }}</div>
            <span class="rounded-full px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow" :class="statusTone(controllerInputReport.status).badge">{{ statusTone(controllerInputReport.status).label }}</span>
          </div>
          <p class="mt-2 text-sm leading-relaxed text-storm">{{ controllerInputReport.summary }}</p>
          <div class="mt-3 flex flex-wrap gap-2">
            <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-secondary" @click="refreshControllerSnapshot">{{ $t('troubleshooting.controller_detect') }}</button>
            <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-secondary" @click="recordControllerEvent('A / primary button', 1)">{{ $t('troubleshooting.controller_log_a') }}</button>
            <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-secondary" :disabled="controllerRumbleSupported !== true" :aria-describedby="controllerRumbleHint ? 'controller-rumble-hint' : undefined" data-controller-rumble @click="pulseControllerHaptics">{{ $t('troubleshooting.controller_test_rumble') }}</button>
          </div>
          <!-- A disabled rumble test says why, where keyboard and screen-reader users reach it too. -->
          <p v-if="controllerRumbleHint" id="controller-rumble-hint" class="mt-2 text-xs text-storm" data-controller-rumble-hint>{{ controllerRumbleHint }}</p>
          <details class="mt-3 text-xs text-storm">
            <summary class="cursor-pointer text-ice">{{ $t('troubleshooting.advanced_evidence') }}</summary>
            <div class="mt-2 space-y-2">
              <div v-for="check in controllerInputReport.checks" :key="check.key" class="rounded-lg border border-storm/15 bg-void/40 px-3 py-2">
                <div class="font-medium text-silver">{{ reportCheckHeading(check) }} · {{ statusTone(check.status).label }}</div>
                <div>{{ check.detail }}</div>
                <div class="mt-1 text-ice">{{ check.action }}</div>
              </div>
            </div>
          </details>
        </div>

        <div v-if="gamescopeHelperReport" class="surface-subtle border p-4" :class="statusTone(gamescopeHelperReport.status).card" data-readonly>
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <div class="text-sm font-semibold text-silver">{{ $t('troubleshooting.gamescope_helper_tester') }}</div>
            <span class="rounded-full px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow" :class="statusTone(gamescopeHelperReport.status).badge">{{ statusTone(gamescopeHelperReport.status).label }}</span>
          </div>
          <p class="mt-2 text-sm leading-relaxed text-storm">{{ gamescopeHelperReport.summary }}</p>
          <details class="mt-3 text-xs text-storm">
            <summary class="cursor-pointer text-ice">{{ $t('troubleshooting.advanced_evidence') }}</summary>
            <div class="mt-2 space-y-2">
              <div v-for="check in gamescopeHelperReport.checks" :key="check.key" class="rounded-lg border border-storm/15 bg-void/40 px-3 py-2">
                <div class="font-medium text-silver">{{ reportCheckHeading(check) }} · {{ statusTone(check.status).label }}</div>
                <div>{{ check.detail }}</div>
                <div class="mt-1 text-ice">{{ check.action }}</div>
              </div>
            </div>
          </details>
        </div>

        <div class="surface-subtle border p-4" :class="statusTone(postSessionReport.status).card" data-readonly>
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <div class="text-sm font-semibold text-silver">{{ $t('troubleshooting.post_session_report') }}</div>
            <span class="rounded-full px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow" :class="statusTone(postSessionReport.status).badge">{{ postSessionReport.issueOwner }}</span>
          </div>
          <p class="mt-2 text-sm leading-relaxed text-storm">{{ postSessionReport.mainIssue }}</p>
          <p class="mt-2 text-xs leading-relaxed text-storm">{{ postSessionReport.evidenceSummary }}</p>
          <p class="mt-3 text-xs leading-relaxed text-ice">{{ $t('troubleshooting.post_session_next_launch', { profile: postSessionReport.suggestedNextLaunchProfile }) }}</p>
          <details class="mt-3 text-xs text-storm">
            <summary class="cursor-pointer text-ice">{{ $t('troubleshooting.advanced_evidence') }}</summary>
            <pre class="mt-2 whitespace-pre-wrap rounded-lg border border-storm/15 bg-void/50 p-3">{{ postSessionReport.copyText }}</pre>
          </details>
        </div>
      </div>
    </section>

    <section class="section-card space-y-4">
      <div class="troubleshooting-action-row flex flex-col gap-3 lg:flex-row lg:items-start lg:justify-between">
        <div>
          <div class="section-kicker">{{ $t('troubleshooting.recovery_ladder') }}</div>
          <h2 class="section-title">{{ $t('troubleshooting.quick_recovery') }}</h2>
          <p class="section-copy">
            {{ $t('troubleshooting.quick_recovery_desc') }}
            <a href="https://papi-ux.com/docs/troubleshooting/#quick-recovery-ladder" target="_blank" rel="noopener" class="focus-ring text-ice hover:underline">{{ $t('troubleshooting.recovery_docs_link') }}</a>
          </p>
        </div>
        <div class="page-meta">
          <span class="meta-pill">{{ $t('troubleshooting.recovery_guidance') }}</span>
        </div>
      </div>
      <div class="grid gap-3 md:grid-cols-2 xl:grid-cols-4">
        <div class="surface-subtle flex h-full flex-col border-success/15 p-4">
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <span class="rounded-full bg-success/10 px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow text-success">{{ $t('troubleshooting.recovery_rank_1') }}</span>
            <span class="text-[10px] uppercase tracking-eyebrow text-storm">{{ $t('troubleshooting.recovery_rank_1_label') }}</span>
          </div>
          <h3 id="close_apps" class="mt-3 text-lg font-semibold text-silver">{{ $t('troubleshooting.force_close') }}</h3>
          <p class="mt-2 flex-1 text-sm text-storm">{{ $t('troubleshooting.force_close_desc') }}</p>
          <div class="mt-3 rounded-lg border-l-4 border-success bg-twilight/50 p-3 text-silver" v-if="closeAppStatus === true">
            {{ $t('troubleshooting.force_close_success') }}
          </div>
          <div class="mt-3 rounded-lg border-l-4 border-danger bg-twilight/50 p-3 text-silver" v-if="closeAppStatus === false">
            {{ $t('troubleshooting.force_close_error') }}
          </div>
          <div class="mt-4">
            <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-primary" :disabled="closeAppPressed" @click="requestConfirmedAction('forceClose')">
              {{ $t('troubleshooting.force_close') }}
            </button>
          </div>
        </div>

        <div class="surface-subtle flex h-full flex-col border-warning/15 p-4">
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <span class="rounded-full bg-warning/10 px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow text-warning-bright">{{ $t('troubleshooting.recovery_rank_2') }}</span>
            <span class="text-[10px] uppercase tracking-eyebrow text-storm">{{ $t('troubleshooting.recovery_rank_2_label') }}</span>
          </div>
          <h3 id="restart" class="mt-3 text-lg font-semibold text-silver">{{ $t('troubleshooting.restart_polaris') }}</h3>
          <p class="mt-2 flex-1 text-sm text-storm">{{ $t('troubleshooting.restart_polaris_desc') }}</p>
          <div class="mt-3 rounded-lg border-l-4 border-success bg-twilight/50 p-3 text-silver" v-if="serverRestarting">
            {{ $t('troubleshooting.restart_polaris_success') }}
          </div>
          <div class="mt-4">
            <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-primary" :disabled="serverQuitting || serverRestarting" @click="requestConfirmedAction('restart')">
              {{ $t('troubleshooting.restart_polaris') }}
            </button>
          </div>
        </div>

        <div class="surface-subtle flex h-full flex-col border-danger/15 p-4">
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <span class="rounded-full bg-danger/10 px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow text-danger">{{ $t('troubleshooting.recovery_rank_3') }}</span>
            <span class="text-[10px] uppercase tracking-eyebrow text-storm">{{ $t('troubleshooting.recovery_rank_3_label') }}</span>
          </div>
          <h3 id="quit" class="mt-3 text-lg font-semibold text-silver">{{ $t('troubleshooting.quit_polaris') }}</h3>
          <p class="mt-2 flex-1 text-sm text-storm">{{ $t('troubleshooting.quit_polaris_desc') }}</p>
          <div class="mt-3 rounded-lg border-l-4 border-success bg-twilight/50 p-3 text-silver" v-if="serverQuit">
            {{ $t('troubleshooting.quit_polaris_success') }}
          </div>
          <div class="mt-3 rounded-lg border-l-4 border-success bg-twilight/50 p-3 text-silver" v-if="serverQuitting">
            {{ $t('troubleshooting.quit_polaris_success_ongoing') }}
          </div>
          <div class="mt-4">
            <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-danger" :disabled="serverQuitting || serverRestarting" @click="requestConfirmedAction('quit')">
              {{ $t('troubleshooting.quit_polaris') }}
            </button>
          </div>
        </div>

        <div class="surface-subtle flex h-full flex-col border-info/15 p-4" v-if="platform === 'windows'">
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <span class="rounded-full bg-info/10 px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow text-info-bright">{{ $t('troubleshooting.recovery_optional') }}</span>
            <span class="text-[10px] uppercase tracking-eyebrow text-storm">{{ $t('troubleshooting.recovery_display_reset') }}</span>
          </div>
          <h3 id="dd_reset" class="mt-3 text-lg font-semibold text-silver">{{ $t('troubleshooting.dd_reset') }}</h3>
          <p class="mt-2 flex-1 whitespace-pre-line text-sm text-storm">{{ $t('troubleshooting.dd_reset_desc') }}</p>
          <div class="mt-3 rounded-lg border-l-4 border-success bg-twilight/50 p-3 text-silver" v-if="ddResetStatus === true">
            {{ $t('troubleshooting.dd_reset_success') }}
          </div>
          <div class="mt-3 rounded-lg border-l-4 border-danger bg-twilight/50 p-3 text-silver" v-if="ddResetStatus === false">
            {{ $t('troubleshooting.dd_reset_error') }}
          </div>
          <div class="mt-4">
            <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-secondary" :disabled="ddResetPressed" @click="ddResetPersistence">
              {{ $t('troubleshooting.dd_reset') }}
            </button>
          </div>
        </div>
      </div>
    </section>

    <section class="grid gap-4 xl:grid-cols-[minmax(0,1.3fr)_minmax(320px,0.9fr)]">
      <div class="section-card" data-session-snapshot>
        <div class="flex flex-col gap-3 sm:flex-row sm:items-start sm:justify-between">
          <div>
            <h2 id="session_snapshot" class="text-xl font-semibold text-silver">{{ $t('troubleshooting.session_snapshot') }}</h2>
            <p class="mt-2 text-sm text-storm">{{ $t('troubleshooting.session_snapshot_desc') }}</p>
          </div>
          <span class="meta-pill shrink-0 whitespace-nowrap"
                :class="streamStatsConnected ? 'border-success/40 bg-success/10 text-success' : ''">
            {{ streamStatsConnected ? $t('troubleshooting.session_snapshot_connected') : $t('troubleshooting.session_snapshot_disconnected') }}
          </span>
        </div>

        <div v-if="!streamStats" class="mt-4 rounded-xl border border-dashed border-storm/30 bg-deep/40 px-4 py-5 text-sm text-storm">
          {{ $t('troubleshooting.session_snapshot_waiting') }}
        </div>
        <div v-else-if="!streamStats.streaming" class="mt-4 rounded-xl border border-dashed border-storm/30 bg-deep/40 px-4 py-5 text-sm text-storm">
          {{ $t('troubleshooting.session_snapshot_idle') }}
        </div>
        <template v-else>
          <div class="mt-4 grid gap-3 sm:grid-cols-2 xl:grid-cols-4" data-session-snapshot-summary>
            <StatTile v-for="item in sessionSnapshotRows.summary" :key="item.label" :label="item.label" :value="item.value" :note="item.note || ''" />
          </div>
          <div class="mt-4 grid gap-3 sm:grid-cols-2" data-session-snapshot-details>
            <StatTile v-for="item in sessionSnapshotRows.details" :key="item.label" :label="item.label" :value="item.value" :note="item.note || ''" />
          </div>
        </template>
      </div>

      <div class="section-card">
        <h2 id="diagnostics" class="text-xl font-semibold text-silver">{{ $t('troubleshooting.diagnostics') }}</h2>
        <p class="mt-2 text-sm text-storm">{{ $t('troubleshooting.diagnostics_desc') }}</p>
        <div v-if="groupedRecentIssues.length" class="mt-4 rounded-xl border border-storm/20 bg-deep/40 p-4" data-readonly>
          <div class="troubleshooting-card-header flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.recent_incidents') }}</div>
            <div class="text-xs text-storm">{{ groupedRecentIssues.length }} {{ $t('troubleshooting.visible_now') }}</div>
          </div>
          <div class="mt-3 space-y-2">
            <div v-for="(entry, index) in groupedRecentIssues" :key="`${entry.level}-${entry.message}-${index}`" class="rounded-lg border border-storm/15 bg-void/40 px-3 py-2">
              <div class="flex items-start gap-3">
                <span class="rounded-full px-2 py-0.5 text-[10px] font-semibold uppercase tracking-eyebrow"
                      :class="entry.level === 'Fatal'
                        ? 'border border-danger/30 bg-danger/10 text-danger-bright'
                        : entry.level === 'Warning'
                          ? 'border border-warning/30 bg-warning/10 text-warning-bright'
                          : 'border border-storm/30 bg-deep/60 text-storm'">
                  {{ entry.level }}
                </span>
                <div class="min-w-0 flex-1">
                  <div class="text-sm text-silver break-words">{{ entry.message }}</div>
                  <div class="mt-2 flex flex-wrap items-center gap-2 text-[11px] text-storm">
                    <span>{{ entry.timestamp }}</span>
                    <span v-if="entry.count > 1" class="rounded-full border border-storm/20 bg-void/50 px-2 py-0.5">{{ entry.count }}×</span>
                  </div>
                </div>
              </div>
            </div>
          </div>
        </div>
        <div v-else class="mt-4 rounded-xl border border-dashed border-storm/25 bg-deep/35 px-4 py-5 text-sm text-storm">
          {{ $t('troubleshooting.recent_incidents_empty') }}
        </div>
        <div class="mt-4 rounded-xl border border-info/20 bg-info/10 px-4 py-3 text-sm text-info-bright">
          {{ $t('troubleshooting.support_redaction_notice') }}
          <a href="https://papi-ux.com/docs/troubleshooting/#what-is-redacted" target="_blank" rel="noopener" class="focus-ring text-ice hover:underline">{{ $t('troubleshooting.redaction_docs_link') }}</a>
        </div>
        <div class="mt-4 space-y-2" data-report-a-problem>
          <label class="section-kicker block" for="support-user-notes">{{ $t('troubleshooting.report_problem_notes') }}</label>
          <textarea
            id="support-user-notes"
            v-model="userNotes"
            rows="3"
            class="settings-input text-sm"
            :placeholder="$t('troubleshooting.report_problem_notes_placeholder')"
          ></textarea>
          <button class="focus-ring troubleshooting-action-button troubleshooting-action-button-primary w-full sm:w-auto" :disabled="generatingIssueDraft" @click="openPrefilledIssue">
            {{ $t('troubleshooting.report_problem') }}
          </button>
          <p class="text-xs text-storm">
            {{ $t('troubleshooting.report_problem_desc') }}
            <a href="https://papi-ux.com/docs/troubleshooting/#reporting-a-crash" target="_blank" rel="noopener" class="focus-ring text-ice hover:underline">{{ $t('troubleshooting.report_problem_docs_link') }}</a>
          </p>
        </div>
        <div class="mt-4 grid gap-2 sm:grid-cols-2" data-diagnostics-actions>
          <button type="button" class="focus-ring troubleshooting-action-card" data-action-card @click="copyIssueDraft" :disabled="generatingIssueDraft">
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.copy_issue_draft') }}</div>
            <div class="mt-1 text-xs text-storm">{{ $t('troubleshooting.copy_issue_draft_desc') }}</div>
          </button>
          <button type="button" class="focus-ring troubleshooting-action-card" data-action-card @click="downloadIssueDraft" :disabled="generatingIssueDraft">
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.download_issue_draft') }}</div>
            <div class="mt-1 text-xs text-storm">{{ $t('troubleshooting.download_issue_draft_desc') }}</div>
          </button>
          <button type="button" class="focus-ring troubleshooting-action-card" data-action-card @click="copyRecentIssues">
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.copy_recent_issues') }}</div>
            <div class="mt-1 text-xs text-storm">{{ $t('troubleshooting.copy_recent_issues_desc') }}</div>
          </button>
          <button type="button" class="focus-ring troubleshooting-action-card" data-action-card :disabled="downloadingSupportBundle" @click="downloadSupportBundle">
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.download_support_bundle') }}</div>
            <div class="mt-1 text-xs text-storm">{{ $t('troubleshooting.download_support_bundle_desc') }}</div>
          </button>
          <button type="button" class="focus-ring troubleshooting-action-card" data-action-card :disabled="clearingAiCache" @click="clearAiCache">
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.clear_ai_cache') }}</div>
            <div class="mt-1 text-xs text-storm">{{ $t('troubleshooting.clear_ai_cache_desc') }}</div>
          </button>
          <button v-if="platform === 'linux'" type="button" class="focus-ring troubleshooting-action-card" data-action-card :disabled="cleaningStaleVirtualDisplay" @click="requestConfirmedAction('cleanupStaleVirtualDisplay')">
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.cleanup_stale_virtual_display') }}</div>
            <div class="mt-1 text-xs text-storm">{{ $t('troubleshooting.cleanup_stale_virtual_display_desc') }}</div>
          </button>
        </div>
      </div>
    </section>

    <section class="section-card">
      <div class="troubleshooting-log-header flex flex-col gap-3 xl:flex-row xl:items-end xl:justify-between">
        <div>
          <h2 id="logs" class="text-xl font-semibold text-silver">{{ $t('troubleshooting.logs') }}</h2>
          <p class="mt-2 text-sm text-storm">{{ $t('troubleshooting.logs_desc') }}</p>
        </div>
        <div class="flex w-full flex-col gap-3 xl:w-auto xl:items-end">
          <div class="page-meta">
            <span class="meta-pill">{{ logFilterSummary }}</span>
            <span v-if="logsTruncated" class="meta-pill" data-log-tail-truncated>
              {{ $t('troubleshooting.logs_bounded_tail', { start: logStartOffset, end: logEndOffset }) }}
            </span>
            <span v-if="logsReset" class="meta-pill" data-log-tail-reset>
              {{ $t('troubleshooting.logs_window_reset') }}
            </span>
          </div>
          <div class="flex flex-wrap items-center gap-2">
            <button v-for="level in ['All', 'Error', 'Warning', 'Fatal']" :key="level"
                    @click="logLevelFilter = level === 'All' ? null : level"
                    class="focus-ring troubleshooting-filter-button"
                    :aria-pressed="(logLevelFilter || 'All') === level"
                    :class="(logLevelFilter === level || (level === 'All' && !logLevelFilter))
                      ? 'is-active'
                      : ''">
              {{ $t(`troubleshooting.logs_level_${level.toLowerCase()}`) }}
            </button>
          </div>
          <div class="troubleshooting-filter-panel flex w-full flex-col gap-2 sm:flex-row xl:w-auto">
            <input
              type="text"
              name="logs-filter"
              autocomplete="off"
              :aria-label="$t('troubleshooting.logs_find')"
              class="settings-input text-sm sm:w-72"
              v-model="logFilter"
              :placeholder="$t('troubleshooting.logs_find')"
            >
            <button
              class="focus-ring troubleshooting-action-button troubleshooting-action-button-secondary"
              :aria-label="$t('troubleshooting.logs_clear_filters')"
              :disabled="clearingLogs"
              @click="clearLogs"
            >
              {{ $t('troubleshooting.logs_clear') }}
            </button>
          </div>
        </div>
      </div>

        <div v-if="logsLoading" class="mt-4 flex h-[320px] items-center justify-center rounded-xl border border-dashed border-storm/30 bg-deep/40 px-6 text-center">
          <div>
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.logs_loading') }}</div>
            <div class="mt-2 text-sm text-storm">{{ $t('troubleshooting.logs_empty_hint') }}</div>
          </div>
        </div>
        <div v-else-if="hasFilteredLogs" class="mt-4">
          <VirtualLogViewer :logs="actualLogs" :containerHeight="320" @copy="copyLogs" />
        </div>
        <div v-else class="mt-4 flex h-[320px] items-center justify-center rounded-xl border border-dashed border-storm/30 bg-deep/40 px-6 text-center">
          <div>
            <div class="text-sm font-medium text-silver">{{ $t('troubleshooting.logs_empty') }}</div>
            <div class="mt-2 text-sm text-storm">{{ $t('troubleshooting.logs_empty_hint') }}</div>
          </div>
        </div>
    </section>
    <ConfirmActionDialog
      v-if="activeConfirmAction"
      v-model="confirmActionOpen"
      :title="activeConfirmAction.title"
      :message="activeConfirmAction.message"
      :impact-items="activeConfirmAction.impactItems"
      :confirm-label="activeConfirmAction.confirmLabel"
      :cancel-label="i18n.t('_common.cancel')"
      :pending="Boolean(pendingConfirmedAction)"
      :pending-label="activeConfirmAction.pendingLabel"
      @confirm="executeConfirmedAction"
    />
  </div>
</template>

<script setup>
import { SESSION_ENCODER_SELECTION } from '../generated/polarisV1Contract.js'
import { ref, computed, onBeforeUnmount, inject } from 'vue'
import { useToast } from '../composables/useToast'
import { useStreamStats } from '../composables/useStreamStats'
import { usePostSessionReport } from '../composables/usePostSessionReport'
import VirtualLogViewer from '../components/VirtualLogViewer.vue'
import ConfirmActionDialog from '../components/ConfirmActionDialog.vue'
import StatTile from '../components/StatTile.vue'
import { useConfigProjection } from '../composables/useConfigProjection'
import { requestHostRestart } from '../restart-host.js'
import {
  buildAnonymizedDiagnosticsBundle,
  buildControllerInputTestReport,
  buildGamescopeHelperReport,
  buildFixMyStreamChecklist,
  buildGithubIssueDraft,
  buildGithubIssueUrl,
  buildNetworkPathTestReport,
  buildSupportSelfTestCopy,
  createExportAddressBook,
  redactSensitiveText,
  sanitizeDiagnosticsValue,
} from '../diagnostics-export.js'
import SpacesDiagnostics from '../components/SpacesDiagnostics.vue'
import { AI_DOCTOR_EXPLANATION_CATEGORIES, explainDoctorWithAi } from '../ai-doctor-explanation.js'
import { aiReadinessCopy, describeAiReadiness } from '../doctor-ai-readiness.js'
import { describePreviousRunBanner } from '../previous-run-banner.js'
import { buildSessionSnapshotRows, summarizeStreamStats } from '../session-snapshot-rows.js'
import { streamClientFamilyLabel } from '../client-family.js'
import { createLogTailState, fetchLogTail } from '../log-tail-state.js'
import { groupRecentIssueLogs } from '../recent-issues.js'
import { statusTone } from '../status-tones.js'
import { doctorIsWaitingForStream, idleHostFindings } from '../doctor-observation.js'
import { nvencCpuFallbackNotice } from '../encoder-fallback-notice.js'
import StreamPacingReadout from '../components/StreamPacingReadout.vue'
import TailscaleConnectionReadout from '../components/TailscaleConnectionReadout.vue'
import { normalizeTailscalePeer } from '../tailscale-connection-readout.js'

const { toast: showToast } = useToast()
const i18n = inject('i18n')
// The same checks are exported in a stable report format. These names belong to the console.
const reportCheckHeadings = new Map([
  ['Display mode', 'Display Mode'],
  ['Host configuration', 'Host Configuration'],
  ['Video frame loss', 'Video Frame Loss'],
  ['Capture path', 'Capture Path'],
  ['Encoder pressure', 'Encoder Pressure'],
  ['Auth / pairing', 'Auth / Pairing'],
  ['Web UI reachable', 'Web UI Reachable'],
  ['Local control TCP listener', 'Local Control TCP Listener'],
  ['Control port', 'Control Port'],
  ['Stream ports', 'Stream Ports'],
  ['LAN / VPN clue', 'LAN / VPN Clue'],
  ['Latency / jitter / loss', 'Latency / Jitter / Loss'],
  ['Recommended bitrate ceiling', 'Recommended Bitrate Ceiling'],
  ['Client button events', 'Client Button Events'],
  ['Native virtual controller', 'Native Virtual Controller'],
  ['Controller number / multi-pad', 'Controller Number / Multi-Pad'],
  ['Rumble / haptics', 'Rumble / Haptics'],
  ['Host physical controller isolation', 'Host Physical Controller Isolation'],
  ['Session launcher', 'Session Launcher'],
  ['Stale copy on PATH', 'Stale Copy on PATH'],
])
const reportCheckHeading = check => reportCheckHeadings.get(check.label) ?? check.label
const { stats: streamStats, connected: streamStatsConnected, receivedAt: streamStatsReceivedAt } = useStreamStats()
// Host truth for this page: the settings projection feeds the stream display
// and provenance rows, and the AI status says whether an explanation can run.
const projection = useConfigProjection()
const aiStatus = ref(null)
const hostConfig = ref({})

const closeAppPressed = ref(false)
const closeAppStatus = ref(null)
const ddResetPressed = ref(false)
const ddResetStatus = ref(null)
const logs = ref('Loading...')
const logsTruncated = ref(false)
const logsReset = ref(false)
const logStartOffset = ref(0)
const logEndOffset = ref(0)
const clearingLogs = ref(false)
const clearingAiCache = ref(false)
const cleaningStaleVirtualDisplay = ref(false)
const downloadingSupportBundle = ref(false)
const generatingIssueDraft = ref(false)
const lastRun = ref(null)
const crashBannerDismissed = ref(false)
const userNotes = ref('')
const requestingAiDoctorExplanation = ref(false)
const aiDoctorExplanation = ref(null)
const logFilter = ref(null)
const logLevelFilter = ref(null)
let logInterval = null
let logTailState = createLogTailState()
let logRefreshInFlight = null
let logRefreshQueued = false
let logTailGeneration = 0
const serverRestarting = ref(false)
const serverQuitting = ref(false)
const serverQuit = ref(false)
const platform = ref("")
const version = ref("")
const confirmActionOpen = ref(false)
const pendingConfirmedAction = ref(null)
const requestedConfirmAction = ref(null)
const controllerEvents = ref([])
const controllerRumbleSupported = ref(null)
const nativeNetworkPathProbe = ref(null)
const gamescopeHelperProbe = ref(null)

const confirmedActions = computed(() => ({
  forceClose: {
    title: i18n.t('troubleshooting.force_close_confirm_title'),
    message: i18n.t('troubleshooting.force_close_confirm_message'),
    impactItems: [
      i18n.t('troubleshooting.force_close_impact_app'),
      i18n.t('troubleshooting.force_close_impact_clients'),
    ],
    confirmLabel: i18n.t('troubleshooting.force_close'),
    pendingLabel: i18n.t('troubleshooting.force_close_pending'),
    execute: closeApp,
  },
  restart: {
    title: i18n.t('troubleshooting.restart_polaris_confirm_title'),
    message: i18n.t('troubleshooting.restart_polaris_confirm_message'),
    impactItems: [
      i18n.t('troubleshooting.restart_polaris_impact_streams'),
      i18n.t('troubleshooting.restart_polaris_impact_web'),
    ],
    confirmLabel: i18n.t('troubleshooting.restart_polaris'),
    pendingLabel: i18n.t('troubleshooting.restart_polaris_success'),
    execute: restart,
  },
  quit: {
    title: i18n.t('troubleshooting.quit_polaris_confirm_title'),
    message: i18n.t('troubleshooting.quit_polaris_confirm'),
    impactItems: [
      i18n.t('troubleshooting.quit_polaris_impact_streams'),
      i18n.t('troubleshooting.quit_polaris_impact_access'),
    ],
    confirmLabel: i18n.t('troubleshooting.quit_polaris'),
    pendingLabel: i18n.t('troubleshooting.quit_polaris_success_ongoing'),
    execute: quit,
  },
  cleanupStaleVirtualDisplay: {
    title: i18n.t('troubleshooting.cleanup_stale_virtual_display_confirm_title'),
    message: i18n.t('troubleshooting.cleanup_stale_virtual_display_confirm_message'),
    impactItems: [
      i18n.t('troubleshooting.cleanup_stale_virtual_display_impact'),
    ],
    confirmLabel: i18n.t('troubleshooting.cleanup_stale_virtual_display'),
    pendingLabel: i18n.t('troubleshooting.cleanup_stale_virtual_display_pending'),
    execute: cleanupStaleVirtualDisplay,
  },
}))
const activeConfirmAction = computed(() => confirmedActions.value[requestedConfirmAction.value] || null)

function requestConfirmedAction(key) {
  requestedConfirmAction.value = key
  confirmActionOpen.value = true
}

async function executeConfirmedAction() {
  if (!activeConfirmAction.value || pendingConfirmedAction.value) return
  pendingConfirmedAction.value = requestedConfirmAction.value
  try {
    await activeConfirmAction.value.execute()
    confirmActionOpen.value = false
  } finally {
    pendingConfirmedAction.value = null
  }
}

const groupedRecentIssues = computed(() => groupRecentIssueLogs(logs.value, {
  maxSourceLines: 300,
  maxGroups: 8,
}))

const recentIssueSummaryText = computed(() => groupedRecentIssues.value
  .map((entry) => `${entry.timestamp} ${entry.level}: ${entry.message}${entry.count > 1 ? ` (${entry.count}x)` : ''}`.trim())
  .join('\n'))

const fixMyStreamChecklist = computed(() => buildFixMyStreamChecklist({
  stats: streamStats.value || {},
  statsConnected: streamStatsConnected.value,
  logs: logs.value,
  recentIssues: groupedRecentIssues.value,
}))

const doctorPayload = computed(() => streamStats.value?.doctor || null)
const doctorDiagnosisIdle = computed(() => doctorIsWaitingForStream(doctorPayload.value, streamStats.value) || (!streamStats.value?.streaming && !doctorPayload.value))
// Before a stream only the host's current configuration findings are shown (#152); the live rows
// have nothing to measure, and a payload kept from a dropped connection is not current. The
// support bundle still carries the whole checklist.
const visibleChecklist = computed(() => doctorDiagnosisIdle.value
  ? (streamStatsConnected.value ? idleHostFindings(fixMyStreamChecklist.value) : [])
  : fixMyStreamChecklist.value)
// From the host's current report only, like the idle host findings: a payload kept from a dropped
// connection says nothing about the encoder the host holds now.
const encoderFallback = computed(() => streamStatsConnected.value
  ? nvencCpuFallbackNotice(doctorPayload.value?.advanced_evidence?.encoder_selection, (key) => i18n.t(key))
  : null)
const aiDoctorCategoriesText = computed(() => `${i18n.t('troubleshooting.ai_doctor_categories_prefix')} ${AI_DOCTOR_EXPLANATION_CATEGORIES.join(', ')}`)
const doctorPlainDiagnosis = computed(() => {
  if (doctorIsWaitingForStream(doctorPayload.value, streamStats.value)) return {
    title: i18n.t('troubleshooting.doctor_waiting_title'),
    detail: i18n.t('troubleshooting.doctor_waiting_detail'),
    action: i18n.t('troubleshooting.doctor_waiting_action'),
  }
  const doctor = doctorPayload.value
  if (doctor?.simple_state || doctor?.summary || doctor?.diagnosis) {
    const title = doctor.simple_state || doctor.summary || doctor.diagnosis
    // The title is often only "Needs attention", and the summary is what says what happened.
    const summary = doctor.summary && doctor.summary !== title ? doctor.summary : ''
    // Manual guidance carries its next step as the reason Doctor cannot act, which says more than "Manual".
    const action = doctor.safe_recovery_action
    const guidance = action?.kind === 'manual_guidance' ? action.unavailable_reason : ''
    return {
      title,
      detail: doctor.detail || doctor.reason || summary || i18n.t('troubleshooting.doctor_plain_diagnosis_desc'),
      action: guidance || action?.label || action?.id || i18n.t('troubleshooting.doctor_plain_diagnosis_action'),
    }
  }

  const firstProblem = fixMyStreamChecklist.value.find((item) => item.status === 'fail' || item.status === 'warning')
  if (firstProblem) {
    return {
      title: `${firstProblem.label}: ${fixMyStreamStatusLabel(firstProblem.status)}`,
      detail: firstProblem.detail,
      action: firstProblem.action,
    }
  }

  return {
    title: i18n.t('troubleshooting.doctor_plain_diagnosis_empty'),
    detail: i18n.t('troubleshooting.doctor_plain_diagnosis_desc'),
    action: i18n.t('troubleshooting.doctor_plain_diagnosis_action'),
  }
})

const doctorAdvancedItems = computed(() => {
  const s = streamStats.value || {}
  const doctor = doctorPayload.value || {}
  const none = i18n.t('troubleshooting.doctor_none')
  const unknown = i18n.t('troubleshooting.snapshot_unknown')
  const encoderSelection = doctor.advanced_evidence?.encoder_selection || {}
  return [
    { label: i18n.t('troubleshooting.doctor_issue'), value: doctor.primary_issue || none },
    { label: i18n.t('troubleshooting.doctor_action'), value: doctor.safe_recovery_action?.id || none },
    {
      label: i18n.t('troubleshooting.doctor_client'),
      value: s.client_name || s.client_type ||
        (!s.streaming && s.last_session?.client_name ?
          i18n.t('troubleshooting.doctor_client_last', { client: s.last_session.client_name }) :
          unknown),
    },
    { label: i18n.t('troubleshooting.doctor_runtime'), value: s.launch_mode || s.stream_display_mode || s.runtime_backend || unknown },
    { label: i18n.t('troubleshooting.doctor_capture_path'), value: s.capture_path || s.capture_transport || unknown },
    { label: i18n.t('troubleshooting.doctor_capture_reason'), value: s.capture_path_reason || unknown },
    { label: i18n.t('troubleshooting.doctor_encoder'), value: s.encoder || s.encode_target_device || unknown },
    { label: i18n.t('troubleshooting.doctor_detected_gpu_driver'), value: encoderSelection[SESSION_ENCODER_SELECTION.GPU_DRIVER] || unknown },
    { label: i18n.t('troubleshooting.doctor_encoder_policy'), value: encoderSelection[SESSION_ENCODER_SELECTION.POLICY] || unknown },
    { label: i18n.t('troubleshooting.doctor_preferred_encoder'), value: encoderSelection[SESSION_ENCODER_SELECTION.PREFERRED_ENCODER] || unknown },
    { label: i18n.t('troubleshooting.doctor_fallback_encoder'), value: encoderSelection[SESSION_ENCODER_SELECTION.FALLBACK_ENCODER] || none },
    {
      label: i18n.t('troubleshooting.doctor_fallback_used'),
      value: encoderSelection[SESSION_ENCODER_SELECTION.FALLBACK_USED] === true
        ? i18n.t('troubleshooting.doctor_yes')
        : encoderSelection[SESSION_ENCODER_SELECTION.FALLBACK_USED] === false
          ? i18n.t('troubleshooting.doctor_no')
          : unknown,
    },
    { label: i18n.t('troubleshooting.doctor_selection_reason'), value: encoderSelection[SESSION_ENCODER_SELECTION.REASON] || unknown },
    { label: i18n.t('troubleshooting.doctor_stream_stats'), value: summarizeStreamStats(s, i18n.t) },
  ]
})

const networkPathReport = computed(() => buildNetworkPathTestReport({
  nativeProbe: nativeNetworkPathProbe.value,
  host: window.location.hostname,
  originHostname: window.location.hostname,
  mdnsAvailable: window.location.hostname.endsWith('.local'),
}))

// navigator.getGamepads() is not reactive: a computed over it would keep the list it saw when the
// page opened, before any controller was connected. Read it again on Detect and on connect events.
function readBrowserGamepads() {
  if (!navigator.getGamepads) return []
  return Array.from(navigator.getGamepads()).filter(Boolean).map((pad) => ({
    index: pad.index,
    id: pad.id,
    buttons: pad.buttons?.length || 0,
    axes: pad.axes?.length || 0,
  }))
}
const browserGamepads = ref(readBrowserGamepads())
function refreshBrowserGamepads() {
  browserGamepads.value = readBrowserGamepads()
  // Device changes retire the detected capability, even when another controller remains.
  controllerRumbleSupported.value = null
}
window.addEventListener('gamepadconnected', refreshBrowserGamepads)
window.addEventListener('gamepaddisconnected', refreshBrowserGamepads)

const controllerRumbleHint = computed(() => {
  if (controllerRumbleSupported.value === true) return ''
  if (controllerRumbleSupported.value === false) return i18n.t('troubleshooting.controller_rumble_unsupported')
  return i18n.t('troubleshooting.controller_rumble_detect_first')
})

const controllerNativeEvidence = computed(() => streamStats.value?.controller_input || {})

const controllerInputReport = computed(() => buildControllerInputTestReport({
  events: controllerEvents.value,
  gamepads: browserGamepads.value,
  native: controllerNativeEvidence.value,
  rumbleSupported: controllerRumbleSupported.value,
}))

const gamescopeHelperReport = computed(() => buildGamescopeHelperReport(gamescopeHelperProbe.value))

const postSessionReport = usePostSessionReport(streamStats, streamStatsConnected, logs)

const supportSelfTestCopy = computed(() => buildSupportSelfTestCopy({
  network: networkPathReport.value,
  controller: controllerInputReport.value,
  postSession: postSessionReport.value,
}))

function recordControllerEvent(label, pad = 1) {
  controllerEvents.value = [
    ...controllerEvents.value.slice(-15),
    { pad, control: label, type: 'manual', at: new Date().toISOString() },
  ]
}

function refreshControllerSnapshot() {
  refreshBrowserGamepads()
  const pads = browserGamepads.value
  if (pads.length) {
    controllerRumbleSupported.value = Array.from(navigator.getGamepads?.() || []).some(canVibrate)
    recordControllerEvent('Browser Gamepad Visible', pads[0].index + 1)
  } else {
    recordControllerEvent('Manual Button Sample', 1)
  }
}

function canVibrate(pad) {
  return typeof pad?.vibrationActuator?.playEffect === 'function'
}

async function pulseControllerHaptics() {
  // The same test Detect uses, so the button never enables for a controller this cannot pulse.
  const pad = Array.from(navigator.getGamepads?.() || []).find(canVibrate)
  if (!pad) return
  try {
    await pad.vibrationActuator.playEffect('dual-rumble', {
      duration: 180,
      strongMagnitude: 0.35,
      weakMagnitude: 0.25,
    })
  } catch {
    // The browser may refuse or interrupt the effect; say so instead of failing silently.
    showToast(i18n.t('troubleshooting.controller_rumble_failed'), 'error')
    return
  }
  recordControllerEvent('Optional Rumble Pulse', pad.index + 1)
}

function copySupportSelfTests() {
  navigator.clipboard.writeText(supportSelfTestCopy.value)
  showToast(i18n.t('troubleshooting.self_tests_copied'), 'success')
}

function fixMyStreamStatusLabel(status) {
  if (status === 'pass') return i18n.t('troubleshooting.fix_my_stream_status_pass')
  if (status === 'fail') return i18n.t('troubleshooting.fix_my_stream_status_fail')
  if (status === 'info') return i18n.t('troubleshooting.fix_my_stream_status_info')
  return i18n.t('troubleshooting.fix_my_stream_status_warning')
}

const sessionSnapshotRows = computed(() => buildSessionSnapshotRows(streamStats.value, i18n.t, {
  streamDisplay: projection.ok.value ? projection.streamDisplay.value : null,
  provenance: projection.ok.value ? projection.provenance.value : null,
}))

// The panel copy names the real state of the optional explanation: signed in,
// key saved, login missing, or off. It stops calling a working setup disabled.
const aiReadiness = computed(() => describeAiReadiness(aiStatus.value, hostConfig.value || {}))
const aiReadinessText = computed(() => aiReadinessCopy(aiReadiness.value, i18n.t))

async function refreshAiStatus() {
  aiStatus.value = await safeFetchJson('./api/ai/status')
}

const actualLogs = computed(() => {
  if (!logFilter.value && !logLevelFilter.value) return logs.value
  let lines = logs.value.split("\n")
  if (logLevelFilter.value) {
    lines = lines.filter(x => x.includes(logLevelFilter.value + ':'))
  }
  if (logFilter.value) {
    lines = lines.filter(x => x.indexOf(logFilter.value) !== -1)
  }
  return lines.join("\n")
})

const logsLoading = computed(() => logs.value === 'Loading...')
const hasFilteredLogs = computed(() => actualLogs.value.trim().length > 0)
const logFilterSummary = computed(() => {
  const parts = []
  parts.push(logLevelFilter.value ? `${logLevelFilter.value} only` : i18n.t('troubleshooting.logs_filter_all'))
  if (logFilter.value) {
    parts.push(i18n.t('troubleshooting.logs_filter_query', { query: logFilter.value }))
  } else {
    parts.push(i18n.t('troubleshooting.logs_filter_live'))
  }
  return parts.join(' · ')
})

function resetLogTailState() {
  ++logTailGeneration
  logTailState = createLogTailState()
  logs.value = ''
  logsTruncated.value = false
  logsReset.value = false
  logStartOffset.value = 0
  logEndOffset.value = 0
}

function refreshLogs() {
  if (logRefreshInFlight) {
    logRefreshQueued = true
    return logRefreshInFlight
  }

  const generation = logTailGeneration
  const hadCursor = logTailState.endOffset !== null
  logRefreshInFlight = fetchLogTail(logTailState)
    .then((nextState) => {
      if (generation !== logTailGeneration) return
      logTailState = nextState
      logs.value = nextState.text
      logsTruncated.value = nextState.truncated
      logsReset.value = hadCursor && nextState.reset
      logStartOffset.value = nextState.startOffset ?? 0
      logEndOffset.value = nextState.endOffset ?? 0
    })
    .catch(error => console.error("Error fetching logs:", error))
    .finally(() => {
      logRefreshInFlight = null
      if (logRefreshQueued) {
        logRefreshQueued = false
        refreshLogs()
      }
    })
  return logRefreshInFlight
}

function refreshNetworkPathProbe() {
  fetch("./api/support/network-path-probe", { credentials: 'include' })
    .then((response) => {
      if (!response.ok) throw new Error(`HTTP ${response.status}`)
      return response.json()
    })
    .then((probe) => {
      nativeNetworkPathProbe.value = probe?.status === false ? null : probe
    })
    .catch((error) => {
      console.error("Error fetching network path probe:", error)
      nativeNetworkPathProbe.value = null
    })
}

function refreshGamescopeHelperProbe() {
  fetch("./api/support/gamescope-helper", { credentials: 'include' })
    .then((response) => {
      if (!response.ok) throw new Error(`HTTP ${response.status}`)
      return response.json()
    })
    .then((probe) => {
      gamescopeHelperProbe.value = probe?.status === false ? null : probe
    })
    .catch((error) => {
      console.error("Error fetching gamescope helper probe:", error)
      gamescopeHelperProbe.value = null
    })
}

function closeApp() {
  closeAppPressed.value = true
  return fetch("./api/apps/close", {
    credentials: 'include',
    method: 'POST',
    headers: { 'Content-Type': 'application/json' }
  })
    .then((r) => r.json())
    .then((r) => {
      closeAppStatus.value = r.status
      if (!r.status) throw new Error(r.error || 'Failed to close app')
      showToast(i18n.t('troubleshooting.force_close_success') || 'Application closed successfully.', 'success')
      setTimeout(() => { closeAppStatus.value = null }, 5000)
    })
    .catch((error) => {
      closeAppStatus.value = false
      console.error(error)
      showToast(i18n.t('troubleshooting.force_close_error') || 'Error while closing application.', 'error')
      throw error
    })
    .finally(() => {
      closeAppPressed.value = false
    })
}

function copyLogs() {
  if (!actualLogs.value.trim()) {
    showToast(i18n.t('troubleshooting.copy_logs_empty') || 'No visible logs to copy.', 'info')
    return
  }
  // Every other export path redacts. This one did not, so a log line
  // holding a credential went to the clipboard intact and straight into
  // wherever it was pasted.
  navigator.clipboard.writeText(redactSensitiveText(actualLogs.value))
  showToast(i18n.t('troubleshooting.copy_logs_success') || 'Visible log lines copied.', 'success')
}

function copyRecentIssues() {
  if (!recentIssueSummaryText.value.trim()) {
    showToast(i18n.t('troubleshooting.copy_recent_issues_empty') || 'No recent warnings or errors to copy.', 'info')
    return
  }

  navigator.clipboard.writeText(redactSensitiveText(recentIssueSummaryText.value))
  showToast(i18n.t('troubleshooting.copy_recent_issues_success') || 'Recent warnings and errors copied.', 'success')
}

function clearLogs() {
  clearingLogs.value = true
  fetch("./api/logs/clear", {
    credentials: 'include',
    method: 'POST',
    headers: { 'Content-Type': 'application/json' }
  })
    .then((r) => r.json())
    .then((r) => {
      if (!r.status) {
        throw new Error(r.error || "Failed to clear logs")
      }

      resetLogTailState()
      showToast(i18n.t('troubleshooting.logs_clear_success') || 'Logs cleared.', 'success')
      refreshLogs()
    })
    .catch((error) => {
      console.error(error)
      showToast(i18n.t('troubleshooting.logs_clear_error') || 'Failed to clear logs.', 'error')
    })
    .finally(() => {
      clearingLogs.value = false
    })
}

async function safeFetchJson(url) {
  try {
    const response = await fetch(url, { credentials: 'include' })
    if (!response.ok) {
      return { _error: `HTTP ${response.status}` }
    }
    return await response.json()
  } catch (error) {
    return { _error: error instanceof Error ? error.message : String(error) }
  }
}

async function safeFetchText(url) {
  try {
    const response = await fetch(url, { credentials: 'include' })
    if (!response.ok) {
      return ''
    }
    return await response.text()
  } catch (error) {
    return ''
  }
}

async function refreshLastRun() {
  const result = await safeFetchJson('./polaris/v1/diagnostics/last-run')
  lastRun.value = result && !result._error ? result : null
}

const previousRunBanner = computed(() => (
  crashBannerDismissed.value ? null : describePreviousRunBanner(lastRun.value, i18n.t)
))

function dismissCrashBanner() {
  crashBannerDismissed.value = true
}

async function openPrefilledIssue() {
  generatingIssueDraft.value = true
  try {
    const context = await collectSupportContext()
    // One address book for the attachment and the public issue, so a device has
    // the same label in both. Separate books number addresses in the order each
    // one meets them, and the two walk the context in different orders.
    const addresses = createExportAddressBook(context)
    // The bundle is downloaded first so the user has the attachment in hand by
    // the time the form opens. Nothing is submitted for them.
    const bundle = buildAnonymizedDiagnosticsBundle(context, { addresses })
    const timestamp = new Date().toISOString().replace(/[:]/g, '-')
    triggerDownload(`polaris-anonymized-diagnostics-${timestamp}.json`, JSON.stringify(bundle, null, 2), 'application/json;charset=utf-8')
    window.open(buildGithubIssueUrl(context, { addresses }), '_blank', 'noopener')
    showToast(i18n.t('troubleshooting.report_problem_success') || 'Support bundle downloaded. Attach it to the issue that just opened.', 'success')
  } catch (error) {
    console.error(error)
    showToast(i18n.t('troubleshooting.report_problem_error') || 'Failed to prepare the report.', 'error')
  } finally {
    generatingIssueDraft.value = false
  }
}

function triggerDownload(filename, content, mimeType) {
  const blob = new Blob([content], { type: mimeType })
  const url = URL.createObjectURL(blob)
  const link = document.createElement('a')
  link.href = url
  link.download = filename
  document.body.appendChild(link)
  link.click()
  document.body.removeChild(link)
  URL.revokeObjectURL(url)
}

function clearAiCache() {
  clearingAiCache.value = true
  fetch("./api/ai/cache/clear", {
    credentials: 'include',
    method: 'POST',
    headers: { 'Content-Type': 'application/json' }
  })
    .then((r) => r.json())
    .then((r) => {
      if (!r.status) {
        throw new Error(r.error || 'Failed to clear AI cache')
      }

      showToast(i18n.t('troubleshooting.clear_ai_cache_success') || 'AI optimization cache cleared.', 'success')
    })
    .catch((error) => {
      console.error(error)
      showToast(i18n.t('troubleshooting.clear_ai_cache_error') || 'Failed to clear AI optimization cache.', 'error')
    })
    .finally(() => {
      clearingAiCache.value = false
    })
}

function cleanupStaleVirtualDisplay() {
  cleaningStaleVirtualDisplay.value = true
  return fetch("./api/virtual-display/cleanup-stale", {
    credentials: 'include',
    method: 'POST',
    headers: { 'Content-Type': 'application/json' }
  })
    .then((r) => r.json())
    .then((r) => {
      if (!r.status) {
        throw new Error(r.error || 'Failed to clean stale virtual display state')
      }

      if (r.cleaned) {
        showToast(i18n.t('troubleshooting.cleanup_stale_virtual_display_success') || 'Stale virtual display state cleaned up.', 'success')
      } else {
        showToast(i18n.t('troubleshooting.cleanup_stale_virtual_display_none') || 'No stale virtual display state was found.', 'info')
      }
    })
    .catch((error) => {
      console.error(error)
      showToast(i18n.t('troubleshooting.cleanup_stale_virtual_display_error') || 'Failed to clean stale virtual display state.', 'error')
    })
    .finally(() => {
      cleaningStaleVirtualDisplay.value = false
    })
}

async function collectSupportContext() {
  const [systemStats, aiStatus, aiCache, aiHistory, config, previousRunLogs, olderRunLogs, kernelGpuMessages, networkConnection] = await Promise.all([
    safeFetchJson('./api/stats/system'),
    safeFetchJson('./api/ai/status'),
    safeFetchJson('./api/ai/cache'),
    safeFetchJson('./api/ai/history'),
    safeFetchJson('./api/config'),
    // The run that crashed cannot serve its own log. This is the retained copy.
    safeFetchText('./polaris/v1/diagnostics/logs/previous'),
    // And the run before it: a freeze, a reboot and an export take one restart, and that
    // restart used to overwrite the run that had been streaming.
    safeFetchText('./polaris/v1/diagnostics/logs/previous?generation=1'),
    // The kernel's own GPU lines for this boot and the previous one, when readable.
    safeFetchJson('./polaris/v1/diagnostics/kernel-gpu'),
    safeFetchJson('./api/network/connection')
  ])

  return {
    crash: lastRun.value || {},
    previous_run_logs: previousRunLogs,
    older_run_logs: olderRunLogs,
    kernel_gpu_messages: kernelGpuMessages,
    silent_failures: streamStats.value?.doctor?.silent_failures || [],
    user_notes: userNotes.value,
    generated_at: new Date().toISOString(),
    platform: platform.value || config.platform || 'unknown',
    version: version.value || config.version || 'unknown',
    browser_user_agent: navigator.userAgent,
    stream_stats_connected: streamStatsConnected.value,
    network_path_probe: nativeNetworkPathProbe.value ? {
      ...nativeNetworkPathProbe.value,
      mediaMeasurementSource: networkPathReport.value.advancedEvidence.mediaMeasurementSource,
    } : null,
    fix_my_stream_checklist: fixMyStreamChecklist.value,
    session_snapshot: streamStats.value,
    network_connection: normalizeTailscalePeer(networkConnection, {
      generation: streamStats.value?.stream_instance_id, streaming: streamStats.value?.streaming === true,
    }),
    client: {
      type: streamStats.value?.client_type || streamClientFamilyLabel(streamStats.value?.client_family) ||
        streamStats.value?.client_name || 'unknown',
      name: streamStats.value?.client_name || '',
    },
    config,
    system_stats: systemStats,
    ai_status: aiStatus,
    ai_cache: aiCache,
    ai_history: aiHistory,
    recent_issues: groupedRecentIssues.value,
    logs: logs.value
  }
}

async function createSupportBundle(providedContext = null) {
  const context = providedContext || await collectSupportContext()
  // The bundle builds its own issue draft, from the same address book as the rest
  // of the export. A draft built here would label addresses from a book of its
  // own, and only agree with the bundle for as long as both happen to meet the
  // same addresses in the same order.
  return buildAnonymizedDiagnosticsBundle(context)
}

async function copyIssueDraft() {
  generatingIssueDraft.value = true
  try {
    const context = await collectSupportContext()
    await navigator.clipboard.writeText(buildGithubIssueDraft(context))
    showToast(i18n.t('troubleshooting.copy_issue_draft_success') || 'Issue draft copied.', 'success')
  } catch (error) {
    console.error(error)
    showToast(i18n.t('troubleshooting.issue_draft_error') || 'Failed to build issue draft.', 'error')
  } finally {
    generatingIssueDraft.value = false
  }
}

async function downloadIssueDraft() {
  generatingIssueDraft.value = true
  try {
    const context = await collectSupportContext()
    const timestamp = new Date().toISOString().replace(/[:]/g, '-')
    triggerDownload(`polaris-issue-draft-${timestamp}.md`, buildGithubIssueDraft(context), 'text/markdown;charset=utf-8')
    showToast(i18n.t('troubleshooting.download_issue_draft_success') || 'Issue draft downloaded.', 'success')
  } catch (error) {
    console.error(error)
    showToast(i18n.t('troubleshooting.issue_draft_error') || 'Failed to build issue draft.', 'error')
  } finally {
    generatingIssueDraft.value = false
  }
}

async function requestAiDoctorExplanation() {
  requestingAiDoctorExplanation.value = true
  try {
    // Provider controls stay local to Polaris. The exported support bundle is
    // intentionally anonymized, so fields such as ai_auth_mode are redacted
    // and must never be recycled as live provider configuration.
    const context = await collectSupportContext()
    // The summary is labelled with the bundle's own book. Handed over raw, an
    // address the bundle already calls [lan-1] would be numbered afresh in the
    // summary, and the explanation would read one device as two.
    const addresses = createExportAddressBook(context)
    const supportBundle = buildAnonymizedDiagnosticsBundle(context, { addresses })
    const config = context.config || {}
    const result = await explainDoctorWithAi({
      aiEnabled: config.ai_enabled === true || config.ai_enabled === 'enabled' || config.ai_enabled === 'true',
      config,
      supportBundle,
      deterministicSummary: sanitizeDiagnosticsValue(doctorPlainDiagnosis.value, new WeakSet(), addresses),
    })
    aiDoctorExplanation.value = result.explanation || null
    if (result.disabled) {
      showToast(result.error || i18n.t('troubleshooting.ai_doctor_disabled'), 'info')
    } else if (!result.status) {
      showToast(i18n.t('troubleshooting.ai_doctor_fallback') || 'AI explanation unavailable; showing deterministic Doctor output.', 'info')
    } else {
      showToast(i18n.t('troubleshooting.ai_doctor_success') || 'AI Doctor explanation ready.', 'success')
    }
  } catch (error) {
    console.error(error)
    showToast(i18n.t('troubleshooting.ai_doctor_error') || 'Failed to request AI Doctor explanation.', 'error')
  } finally {
    requestingAiDoctorExplanation.value = false
  }
}

async function downloadSupportBundle() {
  downloadingSupportBundle.value = true

  try {
    const bundle = await createSupportBundle()

    const timestamp = new Date().toISOString().replace(/[:]/g, '-')
    triggerDownload(`polaris-anonymized-diagnostics-${timestamp}.json`, JSON.stringify(bundle, null, 2), 'application/json;charset=utf-8')
    showToast(i18n.t('troubleshooting.download_support_bundle_success') || 'Support bundle downloaded.', 'success')
  } catch (error) {
    console.error(error)
    showToast(i18n.t('troubleshooting.download_support_bundle_error') || 'Failed to build support bundle.', 'error')
  } finally {
    downloadingSupportBundle.value = false
  }
}

function restart() {
  serverRestarting.value = true
  showToast(i18n.t('troubleshooting.restart_polaris_success') || 'Polaris is restarting...', 'info')

  return requestHostRestart({
    onReady: () => {
      serverRestarting.value = false
      showToast(i18n.t('troubleshooting.restart_ready') || 'Polaris is back online.', 'success')
      refreshLogs()
    },
    onTimeout: () => {
      serverRestarting.value = false
      showToast(i18n.t('troubleshooting.restart_timeout') || 'Restart requested. If the Web UI is still unavailable, wait a moment and refresh manually.', 'info')
    },
  }).catch((e) => {
    serverRestarting.value = false
    console.error(e)
    showToast(i18n.t('troubleshooting.restart_polaris_error') || 'Failed to request Polaris restart.', 'error')
  })
}

function quit() {
  serverQuitting.value = true
  return fetch("./api/quit", {
    credentials: 'include',
    method: 'POST',
    headers: { 'Content-Type': 'application/json' }
  })
  .then(() => {
    serverQuitting.value = false
    serverQuit.value = false
    showToast(i18n.t('troubleshooting.quit_polaris_error') || 'Exit failed!', 'error')
  })
  .catch(() => {
    serverQuitting.value = false
    serverQuit.value = true
    showToast(i18n.t('troubleshooting.quit_polaris_success') || 'Polaris has exited.', 'success')
  })
}

function ddResetPersistence() {
  ddResetPressed.value = true
  fetch("/api/reset-display-device-persistence", {
    credentials: 'include',
    method: 'POST',
    headers: { 'Content-Type': 'application/json' }
  })
    .then((r) => r.json())
    .then((r) => {
      ddResetPressed.value = false
      ddResetStatus.value = r.status
      setTimeout(() => { ddResetStatus.value = null }, 5000)
    })
}

// created() logic
fetch("/api/config")
  .then((r) => r.json())
  .then((r) => {
    platform.value = r.platform
    version.value = r.version || ''
    hostConfig.value = r || {}
  })

logInterval = setInterval(() => { refreshLogs() }, 5000)
refreshLogs()
refreshNetworkPathProbe()
refreshGamescopeHelperProbe()
refreshLastRun()
refreshAiStatus()
projection.load()

onBeforeUnmount(() => {
  clearInterval(logInterval)
  window.removeEventListener('gamepadconnected', refreshBrowserGamepads)
  window.removeEventListener('gamepaddisconnected', refreshBrowserGamepads)
})
</script>

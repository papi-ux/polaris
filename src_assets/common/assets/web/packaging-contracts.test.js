import { chmodSync, mkdirSync, mkdtempSync, readFileSync, rmSync, statSync, symlinkSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { dirname, join } from 'node:path'
import { spawnSync } from 'node:child_process'
import { describe, expect, it } from 'vitest'

const readSource = (path) => readFileSync(join(process.cwd(), path), 'utf8')

describe('AppImage capability removal', () => {
  for (const scenario of ['capability present', 'already removed', 'getcap fails', 'setcap fails']) {
    it(`revokes the resolved binary capability before removing support files (${scenario})`, () => {
      const fixture = mkdtempSync(join(tmpdir(), 'polaris appimage removal '))
      try {
        const appdir = join(fixture, 'AppDir')
        const commands = join(fixture, 'commands')
        const binary = join(fixture, 'real polaris binary')
        const capState = join(fixture, 'capability')
        const log = join(fixture, 'commands.log')
        mkdirSync(join(appdir, 'usr/bin'), { recursive: true })
        mkdirSync(commands)
        writeFileSync(binary, 'fixture')
        symlinkSync(binary, join(appdir, 'usr/bin/polaris'))
        const apprun = join(appdir, 'AppRun')
        writeFileSync(apprun, readSource('packaging/linux/AppImage/AppRun'))
        writeFileSync(log, '')
        if (scenario !== 'already removed') writeFileSync(capState, 'cap_sys_admin=ep')
        writeFileSync(join(commands, 'getcap'), `#!/bin/bash
printf 'getcap|%s\\n' "$1" >> "$APPIMAGE_TEST_LOG"
if [ "$APPIMAGE_TEST_FAILURE" = getcap ]; then exit 9; fi
if [ -f "$APPIMAGE_TEST_CAP_STATE" ]; then printf '%s cap_sys_admin=ep\\n' "$1"; fi
`)
        // No privileged command reaches the host. Only the synthetic capability marker changes.
        writeFileSync(join(commands, 'sudo'), `#!/bin/bash
printf 'sudo' >> "$APPIMAGE_TEST_LOG"
printf '|%s' "$@" >> "$APPIMAGE_TEST_LOG"
printf '\\n' >> "$APPIMAGE_TEST_LOG"
if [ "$1" = setcap ]; then
  if [ "$APPIMAGE_TEST_FAILURE" = setcap ]; then exit 9; fi
  /bin/rm -f "$APPIMAGE_TEST_CAP_STATE"
fi
`)
        chmodSync(join(commands, 'getcap'), 0o755)
        chmodSync(join(commands, 'sudo'), 0o755)
        const run = (alias) => spawnSync('bash', [apprun, alias], {
          encoding: 'utf8',
          env: { ...process.env, PATH: `${commands}:${process.env.PATH}`,
            APPIMAGE_TEST_LOG: log, APPIMAGE_TEST_CAP_STATE: capState,
            APPIMAGE_TEST_FAILURE: scenario.split(' ')[1] === 'fails' ? scenario.split(' ')[0] : '' },
        })
        const result = run('--remove')
        const calls = () => readFileSync(log, 'utf8').trim().split('\n').filter(Boolean)
        if (scenario.endsWith('fails')) {
          expect(result.status).not.toBe(0)
          expect(calls().some((call) => call.startsWith('sudo|rm|'))).toBe(false)
        } else {
          expect(result.status, result.stderr).toBe(0)
          expect(calls()[0]).toBe(`getcap|${binary}`)
          if (scenario === 'capability present') expect(calls()[1]).toBe(`sudo|setcap|-r|${binary}`)
          expect(run('-r').status).toBe(0)
          expect(run('remove').status).toBe(0)
          expect(calls().filter((call) => call.startsWith('sudo|setcap|')))
            .toHaveLength(scenario === 'capability present' ? 1 : 0)
        }
      } finally {
        rmSync(fixture, { force: true, recursive: true })
      }
    })
  }
})

const section = (source, start, end) => {
  const startIndex = source.indexOf(start)
  const endIndex = source.indexOf(end, startIndex + start.length)
  expect(startIndex, `missing section start: ${start}`).toBeGreaterThanOrEqual(0)
  expect(endIndex, `missing section end after ${start}: ${end}`).toBeGreaterThan(startIndex)
  return source.slice(startIndex, endIndex)
}

const yamlStepContaining = (source, marker) => {
  const markerIndex = source.indexOf(marker)
  expect(markerIndex, `missing YAML step marker: ${marker}`).toBeGreaterThanOrEqual(0)
  const stepStart = source.lastIndexOf('\n      - ', markerIndex)
  expect(stepStart, `missing YAML step start before: ${marker}`).toBeGreaterThanOrEqual(0)
  const nextStep = source.indexOf('\n      - ', markerIndex + marker.length)
  return source.slice(stepStart + 1, nextStep >= 0 ? nextStep : source.length)
}

const normalizedShellCommands = (source) => {
  const commands = []
  let pending = ''

  for (const rawLine of source.split('\n')) {
    const trimmed = rawLine.trim()
    if (!pending && (!trimmed || trimmed.startsWith('#'))) continue

    const continued = /\\$/.test(rawLine)
    const piece = continued ? rawLine.trimStart().slice(0, -1) : trimmed
    pending = `${pending}${piece}`

    if (!continued) {
      commands.push(pending.replace(/\s+/g, ' '))
      pending = ''
    }
  }

  if (pending) commands.push(pending.replace(/\s+/g, ' '))
  return commands
}

describe('KMS package capability admission', () => {
  for (const distro of ['Arch', 'SteamOS']) {
    for (const failure of ['', 'chgrp', 'chmod']) {
      it(`${distro} grants capability only after ownership and mode succeed (${failure || 'success'})`, () => {
        const fixture = mkdtempSync(join(tmpdir(), 'polaris-kms-admission-'))
        try {
          const helper = join(fixture, 'helper')
          const log = join(fixture, 'commands')
          const script = join(fixture, 'package.install')
          writeFileSync(helper, 'fixture')
          writeFileSync(script, readSource(`packaging/linux/${distro}/polaris-kms.install`)
            .replace('local helper=/usr/libexec/polaris/polaris-kms', 'local helper="$KMS_TEST_HELPER"'))
          for (const command of ['getent', 'systemd-sysusers', 'chgrp', 'chmod', 'setcap']) {
            const path = join(fixture, command)
            writeFileSync(path, `#!/bin/sh\nprintf '%s %s\\n' '${command}' "$*" >> "$KMS_TEST_LOG"\nif [ "$KMS_TEST_FAILURE" = '${command}' ]; then exit 1; fi\n`)
            chmodSync(path, 0o755)
          }
          const result = spawnSync('bash', ['-c', '. "$1"; post_upgrade', 'kms-test', script], {
            encoding: 'utf8',
            env: { ...process.env, PATH: `${fixture}:${process.env.PATH}`, KMS_TEST_HELPER: helper,
              KMS_TEST_LOG: log, KMS_TEST_FAILURE: failure },
          })
          const commands = readFileSync(log, 'utf8').trim().split('\n')
          if (failure) {
            expect(result.status).toBe(1)
            expect(result.stderr).toContain('refusing the capability')
            // Only the revocation is attempted after a permission failure.
            expect(commands.filter((command) => command.startsWith('setcap '))).toEqual([`setcap -r ${helper}`])
          } else {
            expect(result.status, result.stderr).toBe(0)
            expect(commands.slice(-3)).toEqual([`chgrp polaris-kms ${helper}`, `chmod 0750 ${helper}`, `setcap cap_sys_admin+ep ${helper}`])
          }
        } finally {
          rmSync(fixture, { force: true, recursive: true })
        }
      })
    }
  }
})

describe('package notes on DRM/KMS capture', () => {
  // An update used to replace the binary that held the capability, so the notes said to repeat the
  // step after every one. The polaris-kms package carries it now, and a note that still says so
  // sends people to redo what the package keeps, and never mentions the package at all.
  const notes = {
    'deb and rpm': (fixture) => {
      // udevadm is stubbed so the hook reloads nothing on the machine running the test.
      const udevadm = join(fixture, 'udevadm')
      writeFileSync(udevadm, '#!/bin/sh\nexit 0\n')
      chmodSync(udevadm, 0o755)
      return spawnSync('sh', [join(process.cwd(), 'src_assets/linux/misc/postinst')], {
        encoding: 'utf8',
        env: { ...process.env, PATH: `${fixture}:${process.env.PATH}` },
      })
    },
    Arch: () => spawnSync('bash', ['-c', '. "$1"; post_upgrade', 'notes',
      join(process.cwd(), 'packaging/linux/Arch/polaris.install')], { encoding: 'utf8' }),
    SteamOS: () => spawnSync('bash', ['-c', '. "$1"; post_upgrade', 'notes',
      join(process.cwd(), 'packaging/linux/SteamOS/polaris.install')], { encoding: 'utf8' }),
  }

  for (const [label, run] of Object.entries(notes)) {
    it(`${label} says the helper package keeps the capability, not to repeat the step`, () => {
      const fixture = mkdtempSync(join(tmpdir(), 'polaris-kms-notes-'))
      try {
        const result = run(fixture)
        expect(result.status, result.stderr).toBe(0)
        const printed = result.stdout.replace(/\s+/g, ' ')
        expect(printed).not.toMatch(/after every update|each update|every install/)
        expect(printed).toContain('Install the polaris-kms package, which keeps the capability across updates')
        expect(printed).toContain('sudo -H polaris --setup-host --enable-kms')
        // The first run may only park the change until the account logs in with the group.
        expect(printed).toContain('If it asks for a new login or a reboot first, do that and run it again.')
      } finally {
        rmSync(fixture, { force: true, recursive: true })
      }
    })
  }
})

describe('removal hooks clean up what only they can', () => {
  // polaris-spaces-setup is the only thing that can remove the SELinux policies it installed, and it
  // ships inside the package, so after removal those policies cannot be removed at all. Every case
  // below is about that one fact: it has to run on a removal, it must not run on an upgrade, and a
  // refusal must not abort the removal, because a half removed package is worse than a stale policy.
  const stubHelper = (fixture, refuse) => {
    const helper = join(fixture, 'polaris-spaces-setup')
    writeFileSync(helper, `#!/bin/sh\nprintf '%s\\n' "spaces-setup $*" >> "$REMOVE_TEST_LOG"\n`
      + (refuse ? 'exit 1\n' : 'exit 0\n'))
    chmodSync(helper, 0o755)
    return helper
  }

  const runHook = (fixture, script, invocation, helper) => {
    const log = join(fixture, 'commands')
    writeFileSync(log, '')
    const result = spawnSync('bash', ['-c', invocation, 'remove-test', script], {
      encoding: 'utf8',
      env: { ...process.env, REMOVE_TEST_LOG: log, REMOVE_TEST_HELPER: helper },
    })
    return { result, calls: readFileSync(log, 'utf8').trim() }
  }

  // dpkg passes remove, purge or upgrade; rpm passes how many versions will remain, so 0 is the last
  // one going away and 1 is an upgrade. One script reads both.
  for (const [argument, shouldRemove] of [['remove', true], ['purge', true], ['0', true],
                                          ['upgrade', false], ['1', false]]) {
    it(`the DEB and RPM hook ${shouldRemove ? 'removes' : 'leaves'} the Spaces setup on "${argument}"`, () => {
      const fixture = mkdtempSync(join(tmpdir(), 'polaris-removal-'))
      try {
        const helper = stubHelper(fixture, false)
        const script = join(fixture, 'prerm')
        writeFileSync(script, readSource('src_assets/linux/misc/prerm')
          .replace('spaces_setup=/usr/bin/polaris-spaces-setup', 'spaces_setup="$REMOVE_TEST_HELPER"'))
        const { result, calls } = runHook(fixture, script, `sh "$1" ${argument}`, helper)
        expect(result.status, result.stderr).toBe(0)
        expect(calls).toBe(shouldRemove ? 'spaces-setup remove' : '')
      } finally {
        rmSync(fixture, { force: true, recursive: true })
      }
    })
  }

  it('the DEB and RPM hook survives a helper that refuses, and says how to recover', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-removal-'))
    try {
      const helper = stubHelper(fixture, true)
      const script = join(fixture, 'prerm')
      writeFileSync(script, readSource('src_assets/linux/misc/prerm')
        .replace('spaces_setup=/usr/bin/polaris-spaces-setup', 'spaces_setup="$REMOVE_TEST_HELPER"'))
      const { result, calls } = runHook(fixture, script, 'sh "$1" remove', helper)
      // A refusal must never abort the removal: dpkg would leave the package half configured.
      expect(result.status, result.stderr).toBe(0)
      expect(calls).toBe('spaces-setup remove')
      expect(result.stdout).toContain('/usr/bin/polaris-spaces-setup remove')
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })

  it('the DEB and RPM hook does nothing when the helper was never installed', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-removal-'))
    try {
      const script = join(fixture, 'prerm')
      writeFileSync(script, readSource('src_assets/linux/misc/prerm')
        .replace('spaces_setup=/usr/bin/polaris-spaces-setup', 'spaces_setup="$REMOVE_TEST_HELPER"'))
      const { result, calls } = runHook(fixture, script, 'sh "$1" remove', join(fixture, 'absent'))
      expect(result.status, result.stderr).toBe(0)
      expect(calls).toBe('')
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })

  for (const distro of ['Arch', 'SteamOS']) {
    it(`${distro} pre_remove removes the Spaces setup and names what is left behind`, () => {
      const fixture = mkdtempSync(join(tmpdir(), 'polaris-removal-'))
      try {
        const helper = stubHelper(fixture, false)
        const script = join(fixture, 'package.install')
        writeFileSync(script, readSource(`packaging/linux/${distro}/polaris.install`)
          .replace('local spaces_setup=/usr/bin/polaris-spaces-setup',
            'local spaces_setup="$REMOVE_TEST_HELPER"'))
        const { result, calls } = runHook(fixture, script, '. "$1"; pre_remove', helper)
        expect(result.status, result.stderr).toBe(0)
        expect(calls).toBe('spaces-setup remove')
        // The data nobody else will mention, said at the one moment the user is looking.
        expect(result.stdout).toContain('~/.config/polaris')
      } finally {
        rmSync(fixture, { force: true, recursive: true })
      }
    })

    it(`${distro} declares pre_remove, because pacman runs it only on removal`, () => {
      // An upgrade must not reach it: the replacement package puts the same helper back.
      const source = readSource(`packaging/linux/${distro}/polaris.install`)
      expect(source).toContain('pre_remove() {')
      expect(source).not.toContain('pre_upgrade() {')
    })
  }

  it('both package formats are wired to the same removal script', () => {
    const cmake = readSource('cmake/packaging/linux.cmake')
    expect(cmake).toContain('list(APPEND CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA '
      + '"${POLARIS_SOURCE_ASSETS_DIR}/linux/misc/prerm")')
    expect(cmake).toContain('set(CPACK_RPM_POLARIS_PRE_UNINSTALL_SCRIPT_FILE '
      + '"${POLARIS_SOURCE_ASSETS_DIR}/linux/misc/prerm")')
  })

  it('gives the RPM scripts to the main package only, never to polaris-kms', () => {
    // CPack hands a component with no script of its own the generic CPACK_RPM_*_SCRIPT_FILE. Set
    // there, the prerm rode along into polaris-kms, and removing only the helper ran
    // polaris-spaces-setup remove under a Polaris that stayed installed.
    const cmake = readSource('cmake/packaging/linux.cmake')
    expect(cmake).toContain('set(CPACK_RPM_POLARIS_POST_INSTALL_SCRIPT_FILE '
      + '"${POLARIS_SOURCE_ASSETS_DIR}/linux/misc/postinst")')
    expect(cmake).not.toMatch(/set\(CPACK_RPM_(PRE|POST)_(INSTALL|UNINSTALL)_SCRIPT_FILE\b/)
    expect(cmake).not.toMatch(/set\(CPACK_RPM_KMS_\w*SCRIPT_FILE\b/)
  })
})

const shellExecutableOccurrences = (commands, executable) => {
  const pattern = new RegExp(`(?:^|[;&|(){}]\\s*)(?:(?:if|while|until|elif|then|else|do)\\s+)?(?:!\\s+)?(?:[A-Za-z_][A-Za-z0-9_]*=[^\\s;&|(){}]+\\s+)*(?:sudo\\s+)?(?:[^\\s;&|(){}]+/)?${executable}(?=\\s|$)`, 'g')
  return commands.flatMap((command, index) => (
    [...command.matchAll(pattern)].map((match) => ({ command, index, offset: match.index }))
  ))
}

const shellSyntaxView = (command) => {
  let quote = null
  let doubleQuoteExecutes = false
  let view = ''

  for (let index = 0; index < command.length; index += 1) {
    const character = command[index]
    if (quote) {
      if (character === quote) {
        quote = null
        doubleQuoteExecutes = false
      } else if ((quote === "'" && /[;&|()#]/.test(character))
        || (quote === '"' && !doubleQuoteExecutes && /[;&|()#]/.test(character))) {
        view += '·'
      } else {
        view += character
      }
      continue
    }

    if (character === "'" || character === '"') {
      quote = character
      if (character === '"') {
        const closingQuote = command.indexOf('"', index + 1)
        const quotedText = command.slice(index + 1, closingQuote >= 0 ? closingQuote : command.length)
        doubleQuoteExecutes = quotedText.includes('$(') || quotedText.includes('`')
      }
      continue
    }
    if (character === '\\' && index + 1 < command.length) {
      const escaped = command[index + 1]
      view += /[\s;&|(){}#'"\\]/.test(escaped) ? '·' : escaped
      index += 1
      continue
    }
    if (character === '#' && (index === 0 || /[\s;&|()]/.test(command[index - 1]))) break
    view += character
  }

  return view.trimEnd()
}

const canonicalShellCommands = (commands) => commands.map(shellSyntaxView)
const dynamicShellValue = '__POLARIS_DYNAMIC_SHELL_VALUE__'

const expandStaticShellVariables = (commands) => {
  const values = new Map()
  const blockDepths = shellBlockDepths(commands)
  const expand = (value) => value.replace(
    /\$(?:\{([A-Za-z_][A-Za-z0-9_]*)\}|([A-Za-z_][A-Za-z0-9_]*))/g,
    (reference, braced, bare) => values.get(braced ?? bare) ?? reference,
  )

  return commands.map((command, index) => {
    const controlFlowAssignment = blockDepths[index] !== 0
      || shellFunctionDefinition.test(command)
      || shellFunctionAnywhere.test(command)
      || /(?:^|[;&|]\s*)(?:(?:if|then|elif|else|while|until|for|do|done|case|esac|select|function)\b|\{|\()/.test(command)
    const syntaxView = shellSyntaxView(command)
    const assignments = command.matchAll(
      /(?:^|[;&|{]\s*|(?:^|[;&]\s*)[^;&{}]*\)\s*)(?:(?:if|elif|while|until|then|do|else)\s+)?(?:(?:export|readonly|declare|typeset|local)\s+(?:-[A-Za-z]+\s+)*)?([A-Za-z_][A-Za-z0-9_]*)=(?:"([^"]*)"|'([^']*)'|([^\s;&|]+))(?=\s*(?:[;&|}]|$))/dg,
    )
    for (const assignment of assignments) {
      const [, name, doubleQuoted, singleQuoted, unquoted] = assignment
      const nameIndex = assignment.indices[1][0]
      if (!syntaxView.startsWith(`${name}=`, nameIndex)) continue
      const value = singleQuoted ?? expand(doubleQuoted ?? unquoted)
      values.set(name, controlFlowAssignment ? dynamicShellValue : value)
    }
    for (const loopVariable of syntaxView.matchAll(
      /(?:^|[;&|({]\s*)(?:for|select)\s+([A-Za-z_][A-Za-z0-9_]*)\b/g,
    )) {
      values.set(loopVariable[1], dynamicShellValue)
    }
    return expand(command)
  })
}

const forbiddenShellWrapper = /(?:^|[;&|(){}]\s*)(?:(?:if|while|until|elif|then|else|do)\s+)?(?:!\s+)?(?:[A-Za-z_][A-Za-z0-9_]*=[^\s;&|(){}]+\s+)*(?:sudo\s+)?(?:(?:[^\s;&|(){}]+\/)?sudo(?:\s|$)|alias(?:\s|$)|builtin(?:\s|$)|enable(?:\s|$)|hash(?:\s|$)|command\s+(?!-(?:v|V)\b)|(?:(?:[^\s;&|(){}]+\/)?env|eval|exec|source|\.)\s+|(?:[^\s;&|(){}]+\/)?(?:xargs|find|parallel|time|timeout|nice|nohup|stdbuf|setsid|chroot|unshare|coproc|at|batch|crontab|systemd-run)\s+|(?:[^\s;&|(){}]+\/)?(?:ba|da|z)?sh(?:\s|$))/
const shellFunctionDefinition = /^(?:function\s+[A-Za-z_][A-Za-z0-9_]*(?:\s*\(\s*\))?|[A-Za-z_][A-Za-z0-9_]*\s*\(\s*\))(?:\s*\{)?/
const shellFunctionAnywhere = /(?:^|[;&|]\s*)(?:function\s+[A-Za-z_][A-Za-z0-9_]*(?:\s*\(\s*\))?|[A-Za-z_][A-Za-z0-9_]*\s*\(\s*\))\s*\{/
const sensitiveShellName = '(?:pacstrap|cmake|makepkg|cp|mv|install|rsync|cd|test|shopt|exit|\\[)'
const sensitiveShellShadow = new RegExp(`(?:^|[;&|]\\s*)(?:(?:${sensitiveShellName}\\s*\\(\\s*\\)|function\\s+${sensitiveShellName}(?:\\s*\\(\\s*\\))?)(?:\\s*\\{|$)|alias\\s+${sensitiveShellName}=)`)
const hasForbiddenShellWrapper = (source) => {
  const commands = normalizedShellCommands(source)
  const resolvedCommands = [
    ...canonicalShellCommands(commands),
    ...canonicalShellCommands(expandStaticShellVariables(commands)),
  ]
  return /\$(?:'|")/.test(source)
    || resolvedCommands.some((command) => forbiddenShellWrapper.test(command))
}
const withoutSteamOsRootBoundary = (source) => source.replace(/^chroot "\$STEAMOS_ROOT" /gm, '')
const hasSensitiveShellShadow = (source) => canonicalShellCommands(normalizedShellCommands(source))
  .some((command) => sensitiveShellShadow.test(command))
const hasShellDataBlock = (source) => /<<-?(?!<)/.test(source)
const positionalShellExpansion = /\$(?:[0-9@*#?$!-]|\{(?:[0-9]+|[@*#?$!-])(?:[^}]*)?\})/
const hasPositionalShellExpansion = (command) => positionalShellExpansion.test(command)
const dynamicShellExecutable = /(?:^|[;&|]\s*|(?<![=])\(\s*|(?<!\$)\{\s+)(?:(?:if|while|until|elif|then|else|do)\s+)?(?:!\s+)?(?:[A-Za-z_][A-Za-z0-9_]*=(?:"[^"]*"|'[^']*'|[^\s;&|$`(){}]+)\s+)*(?:sudo\s+)?(?![A-Za-z_][A-Za-z0-9_]*(?:\[[^\]]+\])?\+?=)(?=[^\s;&|]+)[^\s;&|]*(?:__POLARIS_DYNAMIC_SHELL_VALUE__|\$\(|`|\$\{[^}]+\}|\$(?:[A-Za-z_][A-Za-z0-9_]*|[0-9@*#?$!-]))/
const hasDynamicShellExecutable = (commands) => commands.some((command) => (
  dynamicShellExecutable.test(command)
))
const hasIndirectShellBinding = (commands) => commands.some((command) => (
  /(?:^|[;&|(){}]\s*)(?:(?:printf\s+-v|read(?:array)?|mapfile|declare\s+-n|typeset\s+-n)\b|[A-Za-z_][A-Za-z0-9_]*\+=(?!\s*\()|[A-Za-z_][A-Za-z0-9_]*\[[^\]]+\]\+?=)/.test(command)
))
const isShellArrayBinding = (command) => /(?:^|[;&|]\s*)[A-Za-z_][A-Za-z0-9_]*\+?=\s*\(/.test(command)
  || /(?:^|[;&|]\s*)[A-Za-z_][A-Za-z0-9_]*\[[^\]]+\]\+?=/.test(command)
const opensShellBlock = (command) => /(?:^|[;&|]\s*)\{(?:\s+[^}]*)?$/.test(command)
  || command === '('
  || /\$\([^)]*$/.test(command)
  || /^(?:case|for|if|select|until|while)\b/.test(command)
const closesShellBlock = (command) => /^(?:\}|fi|done|esac|\)(?:\s*&&)?)$/.test(command)
const shellBlockDepths = (commands) => {
  let depth = 0
  let awaitingFunctionBrace = false
  let insideBacktickSubstitution = false
  return commands.map((command) => {
    const controlToken = command.replace(/;\s*$/, '')
    const backtickCount = (command.match(/(?<!\\)`/g) ?? []).length
    const standaloneBacktick = controlToken === '`'
    if (insideBacktickSubstitution && standaloneBacktick) {
      depth = Math.max(0, depth - 1)
      insideBacktickSubstitution = false
    }
    if (controlToken === '{' && awaitingFunctionBrace) {
      awaitingFunctionBrace = false
      return depth
    }
    if (closesShellBlock(controlToken)) depth = Math.max(0, depth - 1)
    const commandDepth = depth
    if (shellFunctionDefinition.test(command)) {
      const closesOnSameCommand = /\{.*\}/.test(shellSyntaxView(command))
      if (!closesOnSameCommand) {
        depth += 1
        awaitingFunctionBrace = !command.endsWith('{')
      }
    } else if (opensShellBlock(controlToken)) {
      depth += 1
    }
    if (backtickCount % 2 === 1 && !standaloneBacktick) {
      if (insideBacktickSubstitution) {
        depth = Math.max(0, depth - 1)
        insideBacktickSubstitution = false
      } else {
        depth += 1
        insideBacktickSubstitution = true
      }
    }
    return commandDepth
  })
}

// The Heroic launcher entry is assembled in the HTTP layer, where a unit test
// cannot reach it, so pin the shape that makes it usable: published only after a
// real import, launched detached, and matched against an entry a user added by
// hand so a second import does not stack duplicates.
describe('Heroic library launcher entry', () => {
  const confighttp = readSource('src/confighttp.cpp')

  it('publishes the entry only when a Heroic import actually happened', () => {
    expect(confighttp).toContain('std::optional<game_library::launcher_install_t> imported_heroic_install;')
    expect(confighttp).toContain('imported_heroic_install = heroic->install;')
    expect(confighttp).toContain('if (imported_heroic_install) {')
    expect(confighttp).toContain('ensure_heroic_library_app(fileTree, *imported_heroic_install);')
  })

  it('uses the launcher command for the install that produced the import', () => {
    expect(confighttp).toContain('game_library::heroic_launcher_command(install)')
  })

  it('recognises an entry the user already added', () => {
    expect(confighttp).toContain('boost::iequals(trimmed, "heroic")')
    expect(confighttp).toContain('boost::iequals(trimmed, "setsid heroic")')
  })

  it('runs detached with no foreground command, like the Lutris entry', () => {
    const entry = confighttp.slice(
      confighttp.indexOf('void ensure_heroic_library_app'),
      confighttp.indexOf('void ensure_lutris_library_app'),
    )
    expect(entry).toContain('{"name", "Heroic"}')
    expect(entry).toContain('{"source", "heroic"}')
    expect(entry).toContain('{"cmd", ""}')
    expect(entry).toContain('nlohmann::json::array({launcher_command})')
    expect(entry).toContain('{"auto-detach", true}')
  })
})

describe('Linux packaging contracts', () => {
  it('preserves the generated desktop service command for ordinary menu launches', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-service-contract-'))
    try {
      writeFileSync(join(fixture, 'CMakeLists.txt'), [
        'cmake_minimum_required(VERSION 3.22)',
        'project(PolarisServiceContract LANGUAGES NONE)',
        'set(POLARIS_EXECUTABLE_PATH "/usr/bin/polaris")',
        'include("${POLARIS_SOURCE}/cmake/prep/init.cmake")',
        'configure_file("${POLARIS_SOURCE}/packaging/linux/polaris.service.in"',
        '               "${CMAKE_CURRENT_BINARY_DIR}/polaris.service" @ONLY)',
      ].join('\n'))
      const build = join(fixture, 'build')
      const configure = spawnSync('cmake', [
        '-S', fixture, '-B', build, '-DCMAKE_SYSTEM_NAME=Linux',
        `-DPOLARIS_SOURCE=${process.cwd()}`,
      ], { encoding: 'utf8' })
      expect(configure.status, configure.stdout + configure.stderr).toBe(0)
      const unit = readFileSync(join(build, 'polaris.service'), 'utf8')
      expect(unit.split('\n').filter((line) => line.startsWith('ExecStart=')))
        .toEqual(['ExecStart=/usr/bin/polaris'])
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })

  it('lets the user service outlive the desktop session', () => {
    // A streaming host must keep serving when the desktop session ends: a
    // headless-boot host never has one, and PartOf= stop propagation would end
    // an active remote stream on desktop logout. Ordering (After=) stays, and
    // the desktop-autostart install target stays so desktop hosts keep the
    // late, environment-complete start; boot start is the explicit
    // --setup-host --enable-headless-boot opt-in.
    const unit = readSource('packaging/linux/polaris.service.in')
    expect(unit).toMatch(/^After=graphical-session\.target$/m)
    expect(unit).not.toMatch(/^PartOf=/m)
    expect(unit).toMatch(/^WantedBy=xdg-desktop-autostart\.target$/m)

    const entryHandler = readSource('src/entry_handler.cpp')
    expect(entryHandler).toContain('--enable-headless-boot')
    expect(entryHandler).toContain('--disable-headless-boot')
    expect(entryHandler).toContain('default.target.wants/polaris.service')
    expect(entryHandler).toContain('loginctl enable-linger')
  })

  it('keeps portal/PipeWire capture independent while gating Wayland helpers', () => {
    const cmake = readSource('cmake/compile_definitions/linux.cmake')
    const portalGrab = readSource('src/platform/linux/portal_grab.cpp')
    const portalBlock = section(
      cmake,
      'if(GIO_FOUND AND GIO_UNIX_FOUND AND PIPEWIRE_FOUND)',
      'elseif(GIO_FOUND AND GIO_UNIX_FOUND)',
    )
    const waylandBlock = section(cmake, 'if(WAYLAND_FOUND)', '# x11')

    expect(portalBlock).toContain('POLARIS_BUILD_PORTAL')
    expect(portalBlock).toContain('portal_grab.cpp')
    expect(portalBlock).toContain('portal_session.cpp')
    expect(portalBlock).toContain('pipewire_capture.cpp')
    expect(portalBlock).not.toContain('cage_screencopy')
    expect(portalBlock).not.toContain('kwingrab')
    expect(waylandBlock).toContain('POLARIS_BUILD_WAYLAND')
    expect(waylandBlock).toContain('cage_screencopy.cpp')
    expect(waylandBlock).toContain('kwingrab.cpp')
    expect(cmake).toContain('AND NOT (GIO_FOUND AND GIO_UNIX_FOUND AND PIPEWIRE_FOUND))')
    expect(portalGrab).toMatch(
      /#ifdef POLARIS_BUILD_WAYLAND\s+#include "src\/platform\/linux\/cage_screencopy\.h"\s+#include "src\/platform\/linux\/kwingrab\.h"\s+#endif/,
    )
    expect(portalGrab).toContain('std::shared_ptr<void> kwin;')
    expect(portalGrab).toMatch(/#ifdef POLARIS_BUILD_WAYLAND[\s\S]*?kwingrab::prefer_for_generation\(generation\)[\s\S]*?#endif/)
    expect(portalGrab).toContain('kwingrab::require_for_generation(generation)')
    expect(portalGrab).toMatch(/#ifdef POLARIS_BUILD_WAYLAND[\s\S]*?cage_screencopy::capture\([\s\S]*?#endif/)
  })

  it('names libpipewire in the DEB, because PipeWire audio and portal capture link it and shlibdeps is off', () => {
    const compileCmake = readSource('cmake/compile_definitions/linux.cmake')
    const packagingCmake = readSource('cmake/packaging/linux.cmake')
    const debDependencies = section(packagingCmake, 'set(CPACK_DEBIAN_PACKAGE_DEPENDS', 'set(CPACK_RPM_PACKAGE_REQUIRES')

    // Nothing works out the DEB's library dependencies, so each one the binary links is named by
    // hand. 1.4.13 left this one out, and on an Ubuntu 24.04 without PipeWire the loader refused to
    // start Polaris at all, while CI passed because it installed the package only on the machine
    // that built it. The ubuntu-minimal-install job now installs it on a bare ubuntu:24.04.
    expect(compileCmake).toContain('list(APPEND PLATFORM_LIBRARIES ${PIPEWIRE_LIBRARIES})')
    expect(packagingCmake).toContain('set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)')
    expect(debDependencies).toMatch(/\n\s+libpipewire-0\.3-0t64, \\\n/)
  })

  it('installs Vulkan headers, loader, and shader compiler independently of CUDA', () => {
    const installer = readSource('scripts/install/01-install-deps.sh')
    const distroContracts = [
      ['  fedora)', '  arch)', ['glslc', 'vulkan-loader-devel']],
      ['  arch)', '  debian)', ['shaderc', 'vulkan-headers', 'vulkan-icd-loader']],
      ['  debian)', '  suse)', ['glslang-tools', 'libvulkan-dev']],
      ['  suse)', '  *)', ['shaderc', 'vulkan-devel']],
    ]

    for (const [start, end, vulkanPackages] of distroContracts) {
      const distroBlock = section(installer, start, end)
      const cudaIndex = distroBlock.indexOf('if [ "$WITH_CUDA" = 1 ]; then')
      expect(cudaIndex, `${start} must have a CUDA dependency branch`).toBeGreaterThanOrEqual(0)
      for (const vulkanPackage of vulkanPackages) {
        const vulkanIndex = distroBlock.indexOf(vulkanPackage)
        expect(vulkanIndex, `${start} must install ${vulkanPackage}`).toBeGreaterThanOrEqual(0)
        expect(vulkanIndex, `${start} must install ${vulkanPackage} without CUDA`).toBeLessThan(cudaIndex)
      }
    }
  })

  it('does not create system-prefix directories before privilege selection', () => {
    const installer = readSource('scripts/install/03-install-gamescope-stack.sh')
    expect(installer).not.toContain('mkdir -p "$LIBEXEC_DIR" "$BIN_DIR" "$SYSTEMD_USER_DIR" "$CONFIG_DIR"')
    expect(installer).toContain('mkdir -p "$SYSTEMD_USER_DIR" "$CONFIG_DIR"')
    expect(installer).toMatch(
      /if is_user_prefix; then\s+mkdir -p "\$LIBEXEC_DIR" "\$BIN_DIR"\s+else\s+maybe_sudo mkdir -p "\$LIBEXEC_DIR" "\$BIN_DIR"\s+fi/,
    )
  })

  it('emits the complete private-portal user service graph', () => {
    const session = readSource('nix/modules/session-lib.nix')
    const homeManager = readSource('nix/modules/home-manager.nix')

    for (const unit of [
      'polaris-portal-dbus.service',
      'polaris-portal-gamescope.service',
      'polaris-portal.service',
    ]) {
      expect(session).toContain(`"${unit}" = mkUnit`)
      expect(homeManager).toContain(`systemd.user.services.${unit.replace('.service', '')}`)
    }
    expect(session).toContain('RuntimeDirectory=polaris-portal')
    expect(session).toContain('RuntimeDirectoryMode=0700')
    expect(session).toContain('XDG_DESKTOP_PORTAL_DIR')
    expect(session).toContain('org.freedesktop.impl.portal.desktop.gamescope')
    expect(homeManager).toContain('RuntimeDirectory = "polaris-portal";')
    // Hard dep: private bus only. Portal backend/frontend are Wants= so nested
    // handoff can restart polaris-portal-gamescope without cascade-stopping polaris.
    expect(homeManager).toContain('Requires = [ "polaris-portal-dbus.service" ];')
    const polarisUnit = section(
      homeManager,
      'systemd.user.services.polaris = {',
      'home.activation.polarisConfSeed',
    )
    const homeRequires = section(polarisUnit, 'Requires = [', '];')
    const homeWants = section(polarisUnit, 'Wants = [', '];')
    const generatedPolaris = section(session, '"polaris.service" = mkUnit {', '\n    };')
    const generatedRequires = section(generatedPolaris, 'requires = [', '];')
    const generatedWants = section(generatedPolaris, 'wants = [', '];')
    expect(homeRequires).toContain('"polaris-portal-dbus.service"')
    expect(homeRequires).not.toContain('"polaris-portal-gamescope.service"')
    expect(homeRequires).not.toContain('"polaris-portal.service"')
    expect(generatedRequires).toContain('"polaris-portal-dbus.service"')
    expect(generatedRequires).not.toContain('"polaris-portal-gamescope.service"')
    expect(generatedRequires).not.toContain('"polaris-portal.service"')
    for (const unit of [
      'polaris-portal-dbus.service',
      'polaris-portal-gamescope.service',
      'polaris-portal.service',
    ]) {
      expect(polarisUnit).toContain(`"${unit}"`)
      expect(homeWants).toContain(`"${unit}"`)
      expect(generatedWants).toContain(`"${unit}"`)
    }
  })

  it('requires the private portal through readiness and final startup', () => {
    const session = readSource('nix/modules/session-lib.nix')
    const homeManager = readSource('nix/modules/home-manager.nix')
    const installer = readSource('scripts/install/03-install-gamescope-stack.sh')
    const serviceEnvironment = section(session, 'polarisServiceEnvironment = baseEnvironment // {', '  };')
    const polarisStart = section(
      session,
      'polarisStart = pkgs.writeShellScript "polaris-start"',
      '  waitPortal = pkgs.writeShellScript',
    )
    const waitPortal = section(
      session,
      'waitPortal = pkgs.writeShellScript "polaris-wait-private-screencast"',
      '\n  mkUnit =',
    )

    expect(serviceEnvironment).not.toContain('POLARIS_PORTAL_DBUS_ADDRESS')
    expect(polarisStart).toContain('[ ! -S "$bus_path" ]')
    expect(polarisStart).toContain('status org.freedesktop.portal.Desktop')
    expect(polarisStart).toContain('status org.freedesktop.impl.portal.desktop.gamescope')
    expect(polarisStart).toContain('export POLARIS_PORTAL_DBUS_ADDRESS="$private_address"')
    expect(polarisStart).toMatch(/required private ScreenCast portal disappeared before startup[\s\S]*exit 1/)
    expect(polarisStart).not.toContain('host session portal')
    expect(polarisStart).not.toContain('unix:path=%t/polaris-portal/bus')
    expect(waitPortal).toContain('private_address="unix:path=$bus_path"')
    expect(waitPortal).toContain('bus_deadline=$((SECONDS + 10))')
    expect(waitPortal).toContain('while [ ! -S "$bus_path" ]')
    expect(waitPortal).toContain('--address="$private_address"')
    expect(waitPortal).toMatch(/required private portal bus did not appear[\s\S]*exit 1/)
    expect(waitPortal).toMatch(/required private ScreenCast portal did not become ready[\s\S]*exit 1/)
    expect(waitPortal).not.toContain('using host fallback')
    expect(waitPortal).not.toContain('gamescopegrab may still work')
    expect(waitPortal).not.toContain('busctl --user')
    expect(session).toContain('UnsetEnvironment=WAYLAND_DISPLAY')
    expect(homeManager).toContain('UnsetEnvironment = [ "WAYLAND_DISPLAY" ];')
    expect(installer).toContain('UnsetEnvironment=WAYLAND_DISPLAY')
  })

  it('packages pw-cli and diagnoses stream-size query failures without advertising 0x0', () => {
    const portalPackage = readSource('nix/packages/xdg-desktop-portal-gamescope/default.nix')
    const streamSizePatch = readSource('nix/patches/xdg-desktop-portal-gamescope/01-fix-stream-size.patch')

    expect(portalPackage).toMatch(/\n\s+pipewire,\n/)
    expect(portalPackage).toContain('--prefix PATH : ${lib.makeBinPath [ pipewire ]}')
    expect(streamSizePatch).toContain('.map_err(|error| format!("failed to run pw-cli: {error}"))?;')
    expect(streamSizePatch).toContain('pw-cli exited with')
    expect(streamSizePatch).toContain('pw-cli response contained no Rectangle resolution')
    expect(streamSizePatch).toContain('log::warn!(')
    expect(streamSizePatch).toContain('Err(error) =>')
    expect(streamSizePatch).toContain('omitting stream size')
    expect(streamSizePatch).not.toContain('.output()\n+        .await\n+        .ok()?;')
    expect(streamSizePatch).not.toContain('width = 0;')
    expect(streamSizePatch).not.toContain('height = 0;')
  })

  it('keeps optional gamescope and Steam packages out of required build transactions', () => {
    const deps = readSource('scripts/install/01-install-deps.sh')
    const driver = readSource('scripts/install/install.sh')
    expect(deps).toContain('--gamescope-stack')
    expect(driver).toContain('DEPS_ARGS+=(--gamescope-stack)')
    expect(driver).toContain('--skip-stack) SKIP_STACK=1')
    expect(driver).toContain('if [ "$SKIP_STACK" = 0 ] && [ "$LABWC_ONLY" = 0 ]; then')

    for (const [start, end] of [
      ['  fedora)', '  arch)'],
      ['  arch)', '  debian)'],
      ['  debian)', '  suse)'],
      ['  suse)', '  *)'],
    ]) {
      const distroBlock = section(deps, start, end)
      const optionalIndex = distroBlock.indexOf('if [ "$WITH_GAMESCOPE_STACK" = 1 ]; then')
      expect(optionalIndex, `${start} must isolate gamescope runtime packages`).toBeGreaterThanOrEqual(0)
      expect(distroBlock.indexOf('gamescope'), `${start} gamescope must be optional`).toBeGreaterThan(optionalIndex)
      const steamIndex = distroBlock.search(/steam(?:-installer)?/)
      if (steamIndex >= 0) {
        expect(steamIndex, `${start} Steam must be optional`).toBeGreaterThan(optionalIndex)
      }
    }
  })

  it('ships the gamescope stream launcher and runtime library in every Linux package', () => {
    const cmake = readSource('cmake/packaging/linux.cmake')
    const session = readSource('nix/modules/polaris-gamescope-session.sh')
    const runtimeLibrary = readSource('nix/modules/polaris-gamescope-runtime-lib.sh')
    const archPkgbuild = readSource('packaging/linux/Arch/PKGBUILD')
    const steamOsPkgbuild = readSource('packaging/linux/SteamOS/PKGBUILD')
    const steamOsBuild = readSource('scripts/ci/build-steamos-package.sh')
    const workflow = readSource('.github/workflows/build.yml')
    const archJob = section(workflow, '  arch-build:', '  fedora-clang-build:')
    const ubuntuJob = section(workflow, '  ubuntu-build:', '  fedora-rpm-build:')
    const fedoraJob = section(workflow, '  fedora-rpm-build:', '  release-assets:')
    const packageInstall = section(cmake, 'if(NOT ${POLARIS_BUILD_APPIMAGE})', 'endif()')
    const debDependencies = section(cmake, 'set(CPACK_DEBIAN_PACKAGE_DEPENDS', 'set(CPACK_RPM_PACKAGE_REQUIRES')
    const rpmDependencies = section(cmake, 'set(CPACK_RPM_PACKAGE_REQUIRES', 'if(NOT BOOST_USE_STATIC)')

    expect(session.startsWith('#!/bin/bash\n')).toBe(true)
    expect(runtimeLibrary.startsWith('#!/bin/bash\n')).toBe(true)
    expect(packageInstall).toContain('"${CMAKE_SOURCE_DIR}/nix/modules/polaris-gamescope-session.sh"')
    expect(packageInstall).toContain('RENAME "polaris-gamescope-session"')
    expect(packageInstall).toContain('"${CMAKE_SOURCE_DIR}/nix/modules/polaris-gamescope-runtime-lib.sh"')
    expect(packageInstall.match(/DESTINATION "\$\{CMAKE_INSTALL_BINDIR\}"/g)).toHaveLength(2)
    expect(debDependencies).toContain('bash, \\')
    expect(rpmDependencies).toContain('bash, \\')

    for (const pkgbuild of [archPkgbuild, steamOsPkgbuild]) {
      expect(pkgbuild).toMatch(/depends=\([\s\S]*?\n\s+'bash'\n[\s\S]*?\n\)/)
      expect(pkgbuild).toContain('test -x "$pkgdir/usr/bin/polaris-gamescope-session"')
      expect(pkgbuild).toContain('test -x "$pkgdir/usr/bin/polaris-gamescope-runtime-lib.sh"')
      expect(pkgbuild).toContain('bash -n "$pkgdir/usr/bin/polaris-gamescope-session"')
      expect(pkgbuild).toContain('bash -n "$pkgdir/usr/bin/polaris-gamescope-runtime-lib.sh"')
    }

    for (const packagedPath of [
      '$RECEIPT_ROOT/usr/bin/polaris-gamescope-session',
      '$RECEIPT_ROOT/usr/bin/polaris-gamescope-runtime-lib.sh',
    ]) {
      expect(steamOsBuild).toContain(`test -x "${packagedPath}"`)
    }

    for (const [job, packageKind] of [
      [archJob, 'Arch package'],
      [ubuntuJob, 'Ubuntu DEB'],
      [fedoraJob, 'Fedora RPM'],
    ]) {
      expect(job, `${packageKind} must check the installed gamescope launcher`).toContain('/usr/bin/polaris-gamescope-session')
      expect(job, `${packageKind} must check the installed gamescope runtime library`).toContain('/usr/bin/polaris-gamescope-runtime-lib.sh')
      expect(job, `${packageKind} must syntax-check its gamescope payload`).toContain('bash -n "$gamescope_payload"')
    }
  })

  it('defines one SteamOS build lane per supported SteamOS release', () => {
    const workflow = readSource('.github/workflows/build.yml')
    // Separate jobs with literal names, not a matrix: a skipped matrix job reports one check with its
    // name unexpanded, and the required "SteamOS 3.8 build" check would never report.
    for (const [release, steamOs] of [
      ['3.8', section(workflow, '  steamos-build:', '  steamos-3-9-build:')],
      ['3.9', section(workflow, '  steamos-3-9-build:', '  ubuntu-build:')],
    ]) {
      expect(steamOs).toContain(`    name: SteamOS ${release} build\n`)
      expect(steamOs).not.toContain('${{ matrix')
      expect(steamOs).toContain('scripts/ci/run-steamos-build.sh')
      expect(steamOs).toContain(`POLARIS_STEAMOS_TARGET: '${release}'`)
      expect(steamOs).toContain('--env "POLARIS_STEAMOS_TARGET=$POLARIS_STEAMOS_TARGET"')
      expect(steamOs).toContain(`Polaris-steamos${release}-x86_64.pkg.tar.zst`)
      expect(steamOs).not.toContain('packaging/linux/Arch/PKGBUILD')
      assertSteamOsUpload(steamOs, release)
    }
  })

  const assertSteamOsUpload = (steamOs, release) => {
    const upload = yamlStepContaining(steamOs, `name: Polaris-steamos${release}-package`)
    expect(upload).toContain('uses: actions/upload-artifact@')
    expect(upload).toMatch(new RegExp(`^\\s+name: Polaris-steamos${release.replace('.', '\\.')}-package\\s*$`, 'm'))

    // All three, because the release job refuses a short list and polaris-kms is published from
    // this artifact. The first tag build after the polaris-kms split failed with an empty log
    // because this upload named only the base package while the script wrote both. The debug
    // symbols were added to the same list afterwards, so the host, the helper and the matching
    // symbols all survive artifact collection.
    //
    // Still exact filenames and never a glob: an artifact assembled by pattern is one that can
    // quietly gain a file. That is what this assertion has always been for, and naming each path
    // keeps it rather than relaxing it.
    const uploadPaths = upload.match(/^\s+path:\s*\|\s*$([\s\S]*?)(?=^\s+[a-z-]+:)/m)
    expect(uploadPaths, 'the SteamOS upload must list its paths as a block scalar').not.toBeNull()
    const listedPaths = uploadPaths[1]
      .split('\n')
      .map((line) => line.trim())
      .filter((line) => line.length > 0 && !line.startsWith('#'))
    expect(listedPaths).toHaveLength(3)
    expect(listedPaths.some((line) => line.endsWith(`/Polaris-steamos${release}-x86_64.pkg.tar.zst`))).toBe(true)
    expect(listedPaths.some((line) => line.endsWith(`/Polaris-kms-steamos${release}-x86_64.pkg.tar.zst`))).toBe(true)
    expect(listedPaths.some((line) => line.endsWith(`/Polaris-debug-steamos${release}-x86_64.pkg.tar.zst`))).toBe(true)
    for (const line of listedPaths) {
      expect(line, 'every uploaded SteamOS path must be an exact filename').not.toMatch(/[*?\[]/)
    }
  }

  it('requires signed SteamOS package sources with a pinned Valve keyring for each release', () => {
    const bootstrap = readSource('scripts/ci/run-steamos-build.sh')
    const lines = bootstrap.split('\n')
    // The target table, run as written, decides the repositories and the keyring for each release.
    const tableStart = lines.indexOf('case "$POLARIS_STEAMOS_TARGET" in')
    const tableEnd = lines.indexOf('esac', tableStart + 1)
    expect(tableStart).toBeGreaterThanOrEqual(0)
    expect(tableEnd).toBeGreaterThan(tableStart)
    const table = lines.slice(tableStart, tableEnd + 1).join('\n')
    // The pacman configuration, written as the script writes it, is what pacstrap reads.
    const configStart = lines.indexOf("printf '%s\\n' '[options]' 'Architecture = auto' 'CheckSpace' \\")
    const configEnd = lines.indexOf('done', configStart + 1)
    expect(configStart).toBeGreaterThanOrEqual(0)
    expect(configEnd).toBeGreaterThan(configStart)
    const configBlock = lines.slice(configStart, configEnd + 1).join('\n')
    const show = 'printf \'%s %s %s\\n\' "$STEAMOS_REPOSITORY_SUFFIX" "$HOLO_KEYRING_PACKAGE" "$HOLO_KEYRING_SHA256"'

    for (const [target, suffix, keyring, keyringSha256] of [
      ['3.8', '3.8.1x', 'holo-keyring-20250801-1-any.pkg.tar.zst', 'a5efa4f9c161ce9607fd9dfcccaf2a587baa9acd35eae04d3c01d967dddc9722'],
      ['3.9', '3.9', 'holo-keyring-20250801-2-any.pkg.tar.zst', 'cc21dbcbe1b4130438bbb109bb8382a1513c6e116a9e59ad0b139475ccad4252'],
    ]) {
      const chosen = spawnSync('bash', ['-c', `${table}\n${show}`], {
        encoding: 'utf8', env: { ...process.env, POLARIS_STEAMOS_TARGET: target },
      })
      expect(chosen.status, chosen.stderr).toBe(0)
      expect(chosen.stdout).toBe(`${suffix} ${keyring} ${keyringSha256}\n`)

      const rendered = spawnSync('bash', ['-c', `${configBlock}\ncat "$STEAMOS_PACMAN_CONFIG"`], {
        encoding: 'utf8',
        env: { ...process.env, STEAMOS_REPOSITORY_SUFFIX: suffix, STEAMOS_PACMAN_CONFIG: join(mkdtempSync(join(tmpdir(), 'polaris-steamos-conf-')), 'pacman.conf') },
      })
      expect(rendered.status, rendered.stderr).toBe(0)
      const config = rendered.stdout
      expect(config).toContain('SigLevel = Required DatabaseOptional\n')
      expect(config).toContain('LocalFileSigLevel = Required\n')
      expect(config).not.toMatch(/SigLevel = (?:Never|Optional)/)
      const repoNames = [...config.matchAll(/^\[((?:jupiter|holo|core|extra)(?:-[^\]]+)?)\]$/gm)].map((match) => match[1])
      expect(repoNames).toEqual([`jupiter-${suffix}`, `holo-${suffix}`, `core-${suffix}`, `extra-${suffix}`])
      for (const repo of repoNames) {
        expect(config).toContain(`[${repo}]\nServer = https://steamdeck-packages.steamos.cloud/archlinux-mirror/${repo}/os/$arch\n`)
      }
    }
    for (const unsupported of ['', '3.7', '3.10', '3.9.2', 'latest']) {
      const refused = spawnSync('bash', ['-c', table], {
        encoding: 'utf8', env: { ...process.env, POLARIS_STEAMOS_TARGET: unsupported },
      })
      expect(refused.status, `unexpected status for ${JSON.stringify(unsupported)}`).toBe(1)
      expect(refused.stderr).toContain('POLARIS_STEAMOS_TARGET must be 3.8 or 3.9')
    }
    // The keyring download, its pin and the package install all read the chosen release's names.
    expect(bootstrap).toContain('"https://steamdeck-packages.steamos.cloud/archlinux-mirror/holo-$STEAMOS_REPOSITORY_SUFFIX/os/x86_64/$HOLO_KEYRING_PACKAGE"')
    expect(bootstrap).toContain('"$HOLO_KEYRING_SHA256" \\\n  "/tmp/$HOLO_KEYRING_PACKAGE" | sha256sum -c -')
    // Unset means 3.8, so every existing caller builds exactly the package it built before.
    expect(bootstrap).toContain('POLARIS_STEAMOS_TARGET="${POLARIS_STEAMOS_TARGET-3.8}"')
  })

  it('installs outer-container Git and initializes cleanup state before either is used', () => {
    const bootstrap = readSource('scripts/ci/run-steamos-build.sh')
    const outerInstall = bootstrap.match(/^pacman -Syu --noconfirm --needed ([^\n]+)$/m)?.[1].split(/\s+/) ?? []
    const rootBinding = bootstrap.indexOf('STEAMOS_ROOT=/steamos-root')
    const cleanupTrap = bootstrap.indexOf('trap cleanup EXIT')
    const firstGitUse = bootstrap.search(/^git\s/m)

    expect(outerInstall).toContain('git')
    expect(bootstrap.indexOf('pacman -Syu --noconfirm --needed')).toBeLessThan(firstGitUse)
    expect(rootBinding).toBeGreaterThanOrEqual(0)
    expect(rootBinding).toBeLessThan(cleanupTrap)
  })

  it('keeps the SteamOS root isolated from generic Arch packaging and cross-series pacman caches', () => {
    const workflow = readSource('.github/workflows/build.yml')
    const steamOs = section(workflow, '  steamos-build:', '  ubuntu-build:')
    const bootstrap = readSource('scripts/ci/run-steamos-build.sh')
    const buildScript = readSource('scripts/ci/build-steamos-package.sh')

    for (const source of [steamOs, bootstrap, buildScript]) {
      expect(source).not.toContain('packaging/linux/Arch/PKGBUILD')
      expect(source).not.toContain('/var/cache/pacman/pkg')
    }

    for (const [scriptName, source] of [
      ['run-steamos-build.sh', bootstrap],
      ['build-steamos-package.sh', buildScript],
    ]) {
      const wrapperSource = scriptName === 'run-steamos-build.sh'
        ? withoutSteamOsRootBoundary(source)
        : source
      expect(hasForbiddenShellWrapper(wrapperSource), `${scriptName} must use direct shell commands`).toBe(false)
      expect(hasSensitiveShellShadow(source), `${scriptName} must not shadow contract-sensitive commands`).toBe(false)
      expect(hasShellDataBlock(source), `${scriptName} must not satisfy execution contracts through heredoc data`).toBe(false)
    }

    const bootstrapCommands = normalizedShellCommands(bootstrap)
    const buildCommands = normalizedShellCommands(buildScript)
    const canonicalBootstrapCommands = canonicalShellCommands(bootstrapCommands)
    const expandedBootstrapCommands = canonicalShellCommands(expandStaticShellVariables(bootstrapCommands))
    const canonicalBuildCommands = canonicalShellCommands(buildCommands)
    const rootBindings = canonicalBootstrapCommands
      .map((command, index) => ({ command, index }))
      .filter(({ command }) => /^(?:export\s+|readonly\s+)?STEAMOS_ROOT=/.test(command))
    const rootBindingIndex = rootBindings[0]?.index ?? -1
    const rootBindingValue = rootBindings.length === 1
      ? expandedBootstrapCommands[rootBindingIndex].replace(/^(?:export\s+|readonly\s+)?STEAMOS_ROOT=/, '')
      : null
    const rootTargets = ['STEAMOS_ROOT', rootBindingValue].filter(Boolean)
    const rootReset = 'rm -rf -- "$STEAMOS_ROOT"'
    const rootCreate = 'install -d -m 0755 -- "$STEAMOS_ROOT"'
    const rootResetIndex = bootstrapCommands.indexOf(rootReset)
    const rootCreateIndex = bootstrapCommands.indexOf(rootCreate)
    const rootSelfBind = rootBindingValue ? `mount --bind ${rootBindingValue} ${rootBindingValue}` : null
    const rootSelfBindIndex = rootSelfBind ? expandedBootstrapCommands.indexOf(rootSelfBind) : -1
    const pacstrapIndexes = shellExecutableOccurrences(expandedBootstrapCommands, 'pacstrap')
    const bootstrapBlockDepths = shellBlockDepths(bootstrapCommands)
    const bootstrapTrapCommands = shellExecutableOccurrences(canonicalBootstrapCommands, 'trap')
    const buildTrapCommands = shellExecutableOccurrences(canonicalBuildCommands, 'trap')
    const rootWriterCommands = ['cp', 'install', 'mv', 'rsync', 'tar', 'bsdtar', 'pax', 'star', 'unzip', '7z', 'dd', 'cpio', 'mount', 'zstd', 'lz4', 'gzip', 'ln', 'tee', 'touch', 'truncate']
      .flatMap((executable) => shellExecutableOccurrences(expandedBootstrapCommands, executable))
    const requiredRootBindCommands = rootBindingValue ? [
      `mount --bind /workspace ${rootBindingValue}/mnt`,
      `mount --bind /output ${rootBindingValue}/opt`,
      `mount --bind /etc/resolv.conf ${rootBindingValue}/etc/resolv.conf`,
    ] : []
    const requiredApiMountCommands = rootBindingValue
      ? ['/proc', '/sys', '/dev', '/run'].flatMap((apiPath) => [
          `mount --rbind ${apiPath} ${rootBindingValue}${apiPath}`,
          `mount --make-rslave ${rootBindingValue}${apiPath}`,
        ])
      : []
    const allowedRootMountCommands = [rootSelfBind, ...requiredRootBindCommands, ...requiredApiMountCommands].filter(Boolean)
    const rootBindCommands = shellExecutableOccurrences(expandedBootstrapCommands, 'mount')
      .filter(({ command }) => command.startsWith('mount --bind ') && command !== rootSelfBind)
    const rootReseedCommands = rootWriterCommands
      .filter(({ command, index }) => index !== rootCreateIndex
        && !allowedRootMountCommands.includes(command)
        && rootTargets.some((target) => command.includes(target)))
    const taintedTopLevelRootWriters = rootWriterCommands
      .filter(({ command, index }) => index !== rootCreateIndex
        && bootstrapBlockDepths[index] === 0
        && (command.includes(dynamicShellValue) || hasPositionalShellExpansion(command)))
    const protectedRootArrayBindings = expandedBootstrapCommands
      .filter((command) => isShellArrayBinding(command) && rootTargets.some((target) => command.includes(target)))
    const rootRedirectCommands = expandedBootstrapCommands
      .filter((command) => [...command.matchAll(/\d*(?:>>?|<>)\s*([^\s;&|]+)/g)]
        .some((match) => rootTargets.some((target) => match[1].includes(target))))

    expect(rootBindings, 'STEAMOS_ROOT must have one static binding before bootstrap').toHaveLength(1)
    expect(bootstrapTrapCommands, 'bootstrap must have one static cleanup trap').toHaveLength(1)
    expect(bootstrapTrapCommands[0].command, 'bootstrap cleanup trap must invoke only a static function on EXIT').toMatch(/^trap [A-Za-z_][A-Za-z0-9_]* EXIT$/)
    expect(bootstrapBlockDepths[bootstrapTrapCommands[0].index], 'bootstrap cleanup trap must be armed at top level').toBe(0)
    expect(buildTrapCommands, 'package generation must not defer commands through traps').toEqual([])
    expect(rootBindingIndex, 'STEAMOS_ROOT must be bound before deleting the root').toBeGreaterThanOrEqual(0)
    expect(rootBindingIndex, 'STEAMOS_ROOT must be bound before deleting the root').toBeLessThan(rootResetIndex)
    expect(bootstrapBlockDepths[rootBindingIndex], 'STEAMOS_ROOT must be bound at top level').toBe(0)
    expect(hasDynamicShellExecutable(expandedBootstrapCommands), 'bootstrap commands must not use unresolved dynamic executables').toBe(false)
    expect(hasIndirectShellBinding(expandedBootstrapCommands), 'bootstrap commands must not create indirect shell bindings').toBe(false)
    expect(protectedRootArrayBindings, 'bootstrap commands must not hide the SteamOS root in shell arrays').toEqual([])
    expect(rootResetIndex, 'SteamOS root must be deleted before every bootstrap').toBeGreaterThanOrEqual(0)
    expect(rootCreateIndex, 'SteamOS root must be recreated immediately after deletion').toBe(rootResetIndex + 1)
    expect(rootSelfBindIndex, 'SteamOS root must become a mountpoint immediately after creation').toBe(rootCreateIndex + 1)
    expect(pacstrapIndexes, 'SteamOS root must have exactly one pacstrap population command').toHaveLength(1)
    expect(pacstrapIndexes[0].index, 'nothing except the root self-bind may precede pacstrap').toBe(rootSelfBindIndex + 1)
    expect(
      [rootResetIndex, rootCreateIndex, rootSelfBindIndex, pacstrapIndexes[0].index]
        .map((index) => bootstrapBlockDepths[index]),
      'the clean-root lifecycle must execute at top level',
    ).toEqual([0, 0, 0, 0])
    expect(rootReseedCommands, 'the clean root must not be repopulated through copy, archive, or device commands').toEqual([])
    expect(
      rootBindCommands.map(({ command }) => command),
      'only the checkout and output directories may be bound into the populated root',
    ).toEqual(requiredRootBindCommands)
    expect(
      rootBindCommands.every(({ index }) => index > pacstrapIndexes[0].index && bootstrapBlockDepths[index] === 0),
      'checkout and output binds must execute at top level after pacstrap',
    ).toBe(true)
    expect(taintedTopLevelRootWriters, 'top-level root writers must not depend on branch-sensitive shell state').toEqual([])
    expect(rootRedirectCommands, 'the clean root must not be repopulated through shell redirection').toEqual([])
    const pacstrapCommand = canonicalBootstrapCommands[pacstrapIndexes[0].index]
    const expandedPacstrapCommand = expandedBootstrapCommands[pacstrapIndexes[0].index]
    expect(pacstrapCommand, 'pacstrap must be invoked directly').toMatch(/^pacstrap\s/)
    expect(pacstrapCommand, 'pacstrap must target the freshly recreated SteamOS root').toMatch(
      /^pacstrap -G -M -C \S+ \$STEAMOS_ROOT(?:\s|$)/,
    )
    expect(pacstrapCommand).not.toMatch(/[;&|]/)
    expect(hasPositionalShellExpansion(pacstrapCommand), 'pacstrap must not consume positional shell state').toBe(false)
    expect(expandedPacstrapCommand).not.toMatch(/(?:^|\s)--cachedir(?:=|\s)/)
    for (const shortOption of expandedPacstrapCommand.match(/(?:^|\s)-[A-Za-z]+(?=\s|$)/g) ?? []) {
      expect(shortOption.trim().slice(1), `pacstrap option must not enable host cache reuse: ${shortOption.trim()}`).not.toContain('c')
    }

    expect(buildScript).not.toContain('POLARIS_CONFIGURE_PKGBUILD')
    const expandedBuildCommands = canonicalShellCommands(expandStaticShellVariables(buildCommands))
    expect(hasDynamicShellExecutable(expandedBuildCommands), 'package generation must not use unresolved dynamic executables').toBe(false)
    expect(hasIndirectShellBinding(expandedBuildCommands), 'package generation must not create indirect shell bindings').toBe(false)
    const buildRootMutations = expandedBuildCommands.filter((command) => (
      /(?:^|[\s;&|])(?:(?:export|readonly)\s+)?BUILD_ROOT\+?=/.test(command)
      || /\bunset\s+(?:-[^\s]+\s+)*BUILD_ROOT\b/.test(command)
      || /\bprintf\s+-v\s+BUILD_ROOT\b/.test(command)
    ))
    const importedCmakeState = expandedBuildCommands.filter((command) => (
      /(?:^|[\s;&|])(?:(?:export|readonly)\s+)?(?:CMAKE_TOOLCHAIN_FILE|CMAKE_PROJECT(?:_[A-Za-z0-9_-]+)?_(?:TOP_LEVEL_INCLUDES|INCLUDE|INCLUDE_BEFORE)|CMAKE_USER_MAKE_RULES_OVERRIDE(?:_[A-Za-z0-9_-]+)?)(?:\+?=|:)/.test(command)
    ))
    expect(buildRootMutations, 'BUILD_ROOT must not be reassigned before generating the package').toEqual([])
    expect(importedCmakeState, 'CMake executable import state must not be supplied through shell variables').toEqual([])
    const packageGeneratorSelectors = [
      ...expandedBuildCommands.join('\n').matchAll(/(?:^|\s)-D\s*POLARIS_CONFIGURE_(?!ONLY(?:[:=]|\b))[A-Z0-9_]+(?:[:=][^\s;&|]*)?/g),
    ]
      .map((match) => match[0].replace(/\s+/g, ''))
    const packageGeneratorUnsets = [
      ...expandedBuildCommands.join('\n').matchAll(/(?:^|\s)-U\s*POLARIS_CONFIGURE_(?!ONLY\b)[A-Z0-9_]+\b/g),
    ]
      .map((match) => match[0].replace(/\s+/g, ''))
    expect(packageGeneratorSelectors).toEqual(['-DPOLARIS_CONFIGURE_STEAMOS_PKGBUILD=ON'])
    expect(packageGeneratorUnsets, 'CMake must not unset a package selector after choosing SteamOS').toEqual([])

    const cmakeCommands = shellExecutableOccurrences(expandedBuildCommands, 'cmake')
    const cmakeConfigureCommands = cmakeCommands.filter(
      ({ command }) => command.startsWith('cmake ')
        && command.includes(' -S ')
        && command.includes(' -B ')
        && !/[;&|]/.test(command),
    )
    expect(cmakeCommands, 'SteamOS package build must have exactly one direct CMake invocation').toHaveLength(1)
    expect(cmakeConfigureCommands, 'the sole CMake invocation must be the SteamOS configure command').toEqual(cmakeCommands)
    expect(hasPositionalShellExpansion(cmakeConfigureCommands[0].command), 'CMake configure must not consume positional shell state').toBe(false)
    expect(cmakeConfigureCommands[0].command).toContain('-DPOLARIS_CONFIGURE_STEAMOS_PKGBUILD=ON')
    expect(cmakeConfigureCommands[0].command, 'the CMake configure contract must not be satisfied by inline comments').not.toContain('#')
    expect(cmakeConfigureCommands[0].command, 'CMake must not import unresolved cache or preset state').not.toMatch(
      /(?:^|\s)(?:-C(?:\S|\s|$)|--preset(?:=|\s)|--toolchain(?:=|\s))/,
    )
    expect(cmakeConfigureCommands[0].command, 'CMake must run configure mode rather than an informational or alternate mode').not.toMatch(
      /(?:^|\s)(?:--version|--help(?:-[A-Za-z-]+)?|-E|-P|-N|--build|--install|--open|--find-package|--workflow)(?:=|\s|$)/,
    )
    expect(cmakeConfigureCommands[0].command, 'CMake must not import executable toolchain or project-include state').not.toMatch(
      /-D\s*(?:CMAKE_TOOLCHAIN_FILE|CMAKE_PROJECT(?:_[A-Za-z0-9_-]+)?_(?:TOP_LEVEL_INCLUDES|INCLUDE|INCLUDE_BEFORE)|CMAKE_USER_MAKE_RULES_OVERRIDE(?:_[A-Za-z0-9_-]+)?)(?::[^=\s]+)?=/,
    )

    const pkgbuildDirAssignment = 'STEAMOS_PKGBUILD_DIR="$BUILD_ROOT/packaging/linux/SteamOS"'
    const pkgbuildDirAssignments = buildCommands.filter((command) => command.includes('STEAMOS_PKGBUILD_DIR='))
    const pkgbuildDirMentions = buildCommands.filter((command) => command.includes('STEAMOS_PKGBUILD_DIR'))
    const pkgbuildDirIndex = buildCommands.indexOf(pkgbuildDirAssignment)
    const pkgbuildCheckIndex = buildCommands.indexOf('test -f "$STEAMOS_PKGBUILD_DIR/PKGBUILD"')
    const pkgbuildCdIndex = buildCommands.indexOf('cd "$STEAMOS_PKGBUILD_DIR"')
    const makepkgCommands = shellExecutableOccurrences(expandedBuildCommands, 'makepkg')
    const directMakepkgCommands = makepkgCommands.filter(
      ({ command }) => command.startsWith('makepkg ') && !/[;&|]/.test(command),
    )
    const buildBlockDepths = shellBlockDepths(buildCommands)

    expect(pkgbuildDirAssignments, 'SteamOS PKGBUILD directory must have one immutable binding').toEqual([pkgbuildDirAssignment])
    expect(pkgbuildDirMentions, 'SteamOS PKGBUILD directory must only be bound, checked, and entered').toEqual([
      pkgbuildDirAssignment,
      'test -f "$STEAMOS_PKGBUILD_DIR/PKGBUILD"',
      'cd "$STEAMOS_PKGBUILD_DIR"',
    ])
    expect(pkgbuildDirIndex, 'SteamOS PKGBUILD directory must be assigned from the CMake build root').toBeGreaterThanOrEqual(0)
    expect(cmakeCommands[0].index, 'CMake must immediately consume the immutable build-root binding').toBe(pkgbuildDirIndex + 1)
    expect(pkgbuildCheckIndex, 'generated SteamOS PKGBUILD must be checked immediately after CMake').toBe(cmakeCommands[0].index + 1)
    expect(pkgbuildCdIndex, 'makepkg must enter the generated SteamOS directory').toBe(pkgbuildCheckIndex + 1)
    expect(makepkgCommands, 'SteamOS package build must have exactly one makepkg invocation').toHaveLength(1)
    expect(directMakepkgCommands, 'makepkg must be invoked directly').toHaveLength(1)
    expect(hasPositionalShellExpansion(directMakepkgCommands[0].command), 'makepkg must not consume positional shell state').toBe(false)
    expect(directMakepkgCommands[0].command, 'makepkg must use the generated PKGBUILD in the exact working directory').not.toMatch(
      /(?:^|\s)(?:-p\S*|--buildscript(?:=|\s|$))/,
    )
    expect(directMakepkgCommands[0].index, 'makepkg must consume the checked SteamOS PKGBUILD directory').toBe(pkgbuildCdIndex + 1)
    expect(
      [pkgbuildDirIndex, cmakeCommands[0].index, pkgbuildCheckIndex, pkgbuildCdIndex, directMakepkgCommands[0].index]
        .map((index) => buildBlockDepths[index]),
      'the SteamOS package-generator sequence must execute at top level',
    ).toEqual([0, 0, 0, 0, 0])
  })

  it('keeps the SteamOS package x86_64-only and CUDA-off', () => {
    const pkgbuild = readSource('packaging/linux/SteamOS/PKGBUILD')

    expect(pkgbuild).toContain("arch=('x86_64')")
    expect(pkgbuild).toContain('-DPOLARIS_ENABLE_CUDA=OFF')
    expect(pkgbuild).not.toContain('-D POLARIS_ENABLE_CUDA=OFF')
  })

  for (const target of ['3.8', '3.9']) {
    it(`configures the GCC runtime dependencies for SteamOS ${target}`, () => {
      const fixture = mkdtempSync(join(tmpdir(), 'polaris-steamos-runtime-'))
      try {
        for (const path of [
          'packaging/linux/dev.polaris-stream.app.Polaris.desktop',
          'packaging/linux/dev.polaris-stream.app.Polaris.terminal.desktop',
          'packaging/linux/dev.polaris-stream.app.Polaris.metainfo.xml',
          'packaging/linux/polaris.service.in',
          'packaging/linux/SteamOS/PKGBUILD',
          'packaging/linux/SteamOS/polaris.install',
          'packaging/linux/SteamOS/polaris-kms.install',
        ]) {
          mkdirSync(dirname(join(fixture, path)), { recursive: true })
          writeFileSync(join(fixture, path), readSource(path))
        }
        const output = join(fixture, 'output')
        mkdirSync(output)
        const driver = join(fixture, 'configure.cmake')
        // The real project sets CMake's policies before including this module. A bare -P
        // script otherwise treats if(ON) differently on CMake 3.x and 4.x (CMP0012).
        const minimum = readSource('CMakeLists.txt').match(/^cmake_minimum_required\([^\n]+\)$/m)[0]
        writeFileSync(driver, `${minimum}
set(UNIX TRUE)
set(APPLE FALSE)
set(PROJECT_FQDN "dev.polaris-stream.app.Polaris")
set(POLARIS_CONFIGURE_STEAMOS_PKGBUILD ON)
set(POLARIS_CONFIGURE_ONLY ON)
set(POLARIS_STEAMOS_TARGET "${target}")
set(CMAKE_BINARY_DIR "${output}")
include("${join(process.cwd(), 'cmake/prep/special_package_configuration.cmake')}")
`)
        const result = spawnSync('cmake', ['-P', driver], { encoding: 'utf8', cwd: fixture })
        expect(result.status, result.stderr).toBe(0)
        const generated = readFileSync(join(output, 'packaging/linux/SteamOS/PKGBUILD'), 'utf8')
        const depends = generated.match(/^depends=\(\n([\s\S]*?)\n\)/m)[1]
        const dependencies = [...depends.matchAll(/'([^']+)'/g)].map((match) => match[1])
        // SteamOS 3.9's gcc-libs is an empty umbrella; namcap needs the actual library owners.
        // Keep the 3.8 runtime dependency, whose package still owns both libraries.
        const runtimeNames = dependencies.filter((name) => ['gcc-libs', 'libgcc', 'libstdc++'].includes(name))
        expect(runtimeNames).toEqual(target === '3.8' ? ['gcc-libs'] : ['libgcc', 'libstdc++'])
        expect(generated).not.toContain('@POLARIS_STEAMOS_RUNTIME_DEPENDS@')
      } finally {
        rmSync(fixture, { force: true, recursive: true })
      }
    })
  }

  it('validates exact SteamOS source identity, package metadata, dependencies, and payload', () => {
    const workflow = readSource('.github/workflows/build.yml')
    const steamOs = section(workflow, '  steamos-build:', '  ubuntu-build:')
    const bootstrap = readSource('scripts/ci/run-steamos-build.sh')
    const buildScript = readSource('scripts/ci/build-steamos-package.sh')
    const commonTargets = readSource('cmake/targets/common.cmake')
    const pkgbuild = readSource('packaging/linux/SteamOS/PKGBUILD')
    const reviewedNamcap = readSource('packaging/linux/SteamOS/namcap-reviewed-warnings.txt')
    const reviewedNamcap39 = readSource('packaging/linux/SteamOS/namcap-reviewed-warnings-steamos3.9.txt')

    expect(steamOs).toContain('EXPECTED_SOURCE_COMMIT: ${{ needs.resolve-source.outputs.commit }}')
    expect(steamOs).toContain("git rev-parse 'HEAD^{commit}'")
    expect(steamOs).toContain('test "$POLARIS_BUILD_COMMIT" = "$EXPECTED_SOURCE_COMMIT"')
    expect(steamOs).not.toContain('git fetch --no-tags --force origin "$POLARIS_CHECKOUT_REF"')
    expect(steamOs).toContain('--env "POLARIS_BUILD_COMMIT=$POLARIS_BUILD_COMMIT"')
    expect(bootstrap).toContain('${POLARIS_BUILD_COMMIT:?POLARIS_BUILD_COMMIT is required}')
    expect(bootstrap).not.toMatch(/(?:^|\n)POLARIS_BUILD_COMMIT=/)
    expect(bootstrap).toContain('[ ! -e /workspace/.git ]')

    const exactStatus = 'git -C "$SOURCE_ROOT" status --porcelain=v1 --untracked-files=all --ignore-submodules=none'
    expect(buildScript.split(exactStatus)).toHaveLength(3)
    expect(buildScript).not.toContain('--print-format')
    expect(buildScript).toContain("sed -n 's/^pkgname = //p' \"$RECEIPT_ROOT/.PKGINFO\"")
    expect(buildScript).toContain("sed -n 's/^pkgver = //p' \"$RECEIPT_ROOT/.PKGINFO\"")
    expect(buildScript).toContain("sed -n 's/^arch = //p' \"$RECEIPT_ROOT/.PKGINFO\"")
    // The release number stays literal. A prerelease joins its label to it with no separator, which
    // pacman sorts below that release, and the helper carries that version and depends on it.
    expect(buildScript).toContain('EXPECTED_PKGVER="${BUILD_VERSION}${POLARIS_PRERELEASE_LABEL}-1"')
    expect(buildScript).toContain('if [ "$PACKAGE_IDENTITY" != "polaris|$EXPECTED_PKGVER|x86_64" ]; then')
    expect(buildScript).toContain('if [ "$KMS_IDENTITY" != "polaris-kms|$EXPECTED_PKGVER|x86_64" ]; then')
    expect(buildScript).toContain('if ! grep -Fqx "depend = polaris=$EXPECTED_PKGVER" "$KMS_RECEIPT_ROOT/.PKGINFO"; then')
    expect(buildScript).toContain(
      'if [ -n "$POLARIS_PRERELEASE_LABEL" ] && [ "$(vercmp "$PACKAGE_VERSION" "$BUILD_VERSION-1")" != -1 ]; then',
    )
    expect(buildScript).toContain('PACKAGE_PATHS=(polaris-[0-9]*-x86_64.pkg.tar.zst)')
    expect(buildScript).toContain('CLONE_URL=https://github.com/papi-ux/polaris.git')
    expect(buildScript).toContain("sed -n 's/^depend = //p' \"$RECEIPT_ROOT/.PKGINFO\"")
    expect(bootstrap).toContain('pacman -T "${PACKAGE_DEPENDENCIES[@]}"')
    expect(buildScript).toContain('HOST_BINARIES=("$RECEIPT_ROOT"/usr/bin/polaris-[0-9]*)')
    expect(commonTargets).toContain('-buildmode=pie')
    expect(commonTargets).toContain('-ldflags=-linkmode=external -extldflags=-Wl,-z,relro,-z,now')
    for (const dependency of ['glib2', 'glibc', 'gtk3', 'hicolor-icon-theme', 'libei', 'libpipewire', 'libxkbcommon']) {
      expect(pkgbuild).toContain(`'${dependency}'`)
    }
    expect(buildScript).toContain('PATH=/usr/bin:/bin namcap "$PACKAGE_PATH" > "$RECEIPT_PREFIX-namcap-all.txt"')
    expect(buildScript).toContain('RECEIPT_PREFIX="$OUTPUT_ROOT/steamos$POLARIS_STEAMOS_TARGET"')
    expect(buildScript).toContain('NAMCAP_REVIEWED_LIST="$SOURCE_ROOT/packaging/linux/SteamOS/namcap-reviewed-warnings.txt"')
    expect(buildScript).toContain('LC_ALL=C sort -u "$NAMCAP_REVIEWED_LIST" > "$NAMCAP_ALLOWED"')
    expect(buildScript).toContain('comm -23 "$NAMCAP_ACTUAL" "$NAMCAP_ALLOWED"')
    expect(buildScript).toContain('comm -13 "$NAMCAP_ACTUAL" "$NAMCAP_ALLOWED"')
    expect(buildScript).toContain('if [ -s "$RECEIPT_PREFIX-namcap.txt" ]; then')
    expect(buildScript).toContain('namcap emitted unreviewed warnings or a reviewed warning disappeared')
    expect(buildScript).not.toContain('namcap "$PACKAGE_PATH" > "$RECEIPT_PREFIX-namcap-all.txt" || true')
    const reviewedWarnings = reviewedNamcap.trim().split('\n')
    // Still 18 after LTO and volk namespace isolation removed DT_NEEDED libvulkan.so.1.
    // namcap now calls vulkan-icd-loader potentially unneeded instead of reporting an
    // unused linked library. Both loaders still dlopen it, so the runtime dependency stays.
    // The compute codec had added the unused-library warning while sharing entry-point
    // names with Polaris; replacing that warning is an exact one-for-one change.
    // It was 17 since the Vulkan Video encoder started using vulkan-icd-loader for real:
    // namcap stopped calling that dependency possibly unneeded, and a reviewed warning
    // that no longer appears fails the gate exactly like an unreviewed one, so its line
    // retired with it.
    // It was 18 since labwc left depends for optdepends: it pulled wlroots0.19, which
    // pins libdisplay-info.so=2 and downgraded the libdisplay-info 0.3.0 that SteamOS
    // runs KWin, Mesa, and Vulkan on, so no install could succeed (#442). It was 19
    // after the attach guard started linking libxcb for real, which retired that
    // dependency's line the same way (#415).
    expect(reviewedWarnings).toHaveLength(18)
    expect(reviewedWarnings).toContain(
      "polaris W: Dependency included, but may not be needed ('vulkan-icd-loader')",
    )
    expect(new Set(reviewedWarnings).size).toBe(reviewedWarnings.length)
    expect(reviewedWarnings.every((warning) => warning.startsWith('polaris W: '))).toBe(true)
    // SteamOS 3.9 has its own toolchain and its own reviewed list, gated the same way.
    const reviewedWarnings39 = reviewedNamcap39.trim().split('\n')
    // namcap 3.6 disables its SHSTK rule; the binaries still lack SHSTK. Retiring these
    // two warnings records a linter change, not a change in binary hardening.
    expect(reviewedWarnings39).toEqual(reviewedWarnings.filter((warning) => !warning.includes('GNU_PROPERTY_X86_FEATURE_1_SHSTK')))
    expect(new Set(reviewedWarnings39).size).toBe(reviewedWarnings39.length)
    expect(reviewedWarnings39.every((warning) => warning.startsWith('polaris W: '))).toBe(true)
    // Boost renames its libraries every release. Each soname entry becomes an exact dependency on the
    // Boost this build linked, and the build refuses a binary whose Boost needs are not all bound.
    for (const library of ['filesystem', 'locale', 'log', 'program_options', 'thread']) {
      expect(pkgbuild).toMatch(new RegExp(`depends=\\([\\s\\S]*?\\n  'libboost_${library}\\.so'\\n[\\s\\S]*?\\n\\)`))
    }
    expect(buildScript).toContain('if ! grep -Fqx "depend = ${dependency}=${boost_version}-64" "$RECEIPT_ROOT/.PKGINFO"; then')
    expect(buildScript).toContain('done < "$RECEIPT_PREFIX-boost-sonames.txt"')
    expect(buildScript).toContain('"$RECEIPT_ROOT/usr/bin/polaris-browser-stream-helper"')
    expect(buildScript).toContain('"$RECEIPT_ROOT/usr/share/polaris"')
    expect(buildScript).toContain('"$RECEIPT_ROOT/usr/share/applications/dev.polaris-stream.app.Polaris.desktop"')
    expect(buildScript).toContain('"$RECEIPT_ROOT/usr/lib/systemd/user/polaris.service"')
    // Named for the release number alone: a prerelease's pkgver, 1.5.0beta.2, is not the binary's
    // name, and the reviewed namcap warnings name usr/bin/polaris-1.5.0 either way.
    expect(pkgbuild).toContain('test -x "$pkgdir/usr/bin/polaris-@PROJECT_VERSION@"')
    expect(pkgbuild).toContain('test "$(readlink "$pkgdir/usr/bin/polaris")" = "polaris-@PROJECT_VERSION@"')
    expect(pkgbuild).not.toContain('mv "$pkgdir/usr/bin/polaris"')
    expect(pkgbuild).not.toContain('ln -s "polaris-$pkgver"')
    expect(pkgbuild).not.toContain('ln -s "polaris-@PROJECT_VERSION@"')
    expect(statSync('scripts/check-packaged-binary-paths.sh').mode & 0o111).not.toBe(0)

    const releaseVerifierIndex = workflow.indexOf('      - name: Verify release assets on GitHub release')
    expect(releaseVerifierIndex).toBeGreaterThanOrEqual(0)
    const releaseVerifier = workflow.slice(releaseVerifierIndex)
    for (const requiredBinary of [
      'Polaris-arch-x86_64.pkg.tar.zst',
      'Polaris-fedora44-x86_64.rpm',
      'Polaris-fedora45-x86_64.rpm',
      'Polaris-steamos3.8-x86_64.pkg.tar.zst',
      'Polaris-steamos3.9-x86_64.pkg.tar.zst',
      'Polaris-ubuntu24.04-x86_64.deb',
    ]) {
      expect(releaseVerifier).toContain(requiredBinary)
    }
    expect(releaseVerifier).toContain("find release-assets/final -maxdepth 1 -type f -printf '%f\\n' | sort")
    expect(releaseVerifier).toContain("--json assets --jq '.assets[].name' | sort")
    expect(releaseVerifier).toContain('[ "${expected_assets[*]}" != "${published_assets[*]}" ]')
    expect(releaseVerifier).not.toContain('supported_count')
  })

  it('keeps unpublished candidate sourcing explicit, local-only, and absent from CI', () => {
    const workflow = readSource('.github/workflows/build.yml')
    const bootstrap = readSource('scripts/ci/run-steamos-build.sh')
    const buildScript = readSource('scripts/ci/build-steamos-package.sh')

    expect(workflow).not.toContain('POLARIS_LOCAL_CANDIDATE_BUILD')
    for (const script of [bootstrap, buildScript]) {
      const commands = normalizedShellCommands(script)
      expect(commands).toContain('POLARIS_LOCAL_CANDIDATE_BUILD="${POLARIS_LOCAL_CANDIDATE_BUILD-0}"')
      expect(commands).not.toContain('POLARIS_LOCAL_CANDIDATE_BUILD="${POLARIS_LOCAL_CANDIDATE_BUILD:-0}"')

      const lines = script.split('\n')
      const guardStart = lines.indexOf('POLARIS_LOCAL_CANDIDATE_BUILD="${POLARIS_LOCAL_CANDIDATE_BUILD-0}"')
      const guardEnd = lines.indexOf('fi', guardStart + 1)
      expect(guardStart).toBeGreaterThanOrEqual(0)
      expect(guardEnd).toBeGreaterThan(guardStart)
      const guardScript = lines.slice(guardStart, guardEnd + 1).join('\n')
      for (const [value, expectedStatus] of [[undefined, 0], ['', 1], ['0', 0], ['1', 0], ['2', 1]]) {
        const env = { ...process.env }
        if (value === undefined) delete env.POLARIS_LOCAL_CANDIDATE_BUILD
        else env.POLARIS_LOCAL_CANDIDATE_BUILD = value
        const result = spawnSync('bash', ['-c', guardScript], { encoding: 'utf8', env })
        expect(result.status, `unexpected guard status for ${JSON.stringify(value)}`).toBe(expectedStatus)
        if (expectedStatus !== 0) {
          expect(result.stderr).toContain('POLARIS_LOCAL_CANDIDATE_BUILD must be 0 or 1')
        }
      }
    }
    expect(bootstrap).toContain('chroot "$STEAMOS_ROOT" runuser --user builder --')
    expect(bootstrap).not.toContain('arch-chroot "$STEAMOS_ROOT"')
    expect(bootstrap).toContain('mount --bind "$STEAMOS_ROOT" "$STEAMOS_ROOT"')
    expect(bootstrap).toContain('umount "$STEAMOS_ROOT" 2>/dev/null || true')
    expect(bootstrap).toContain('mount --bind /etc/resolv.conf "$STEAMOS_ROOT/etc/resolv.conf"')
    expect(bootstrap).toContain('umount "$STEAMOS_ROOT/etc/resolv.conf" 2>/dev/null || true')
    for (const apiPath of ['/proc', '/sys', '/dev', '/run']) {
      expect(bootstrap).toContain(`mount --rbind ${apiPath} "$STEAMOS_ROOT${apiPath}"`)
      expect(bootstrap).toContain(`mount --make-rslave "$STEAMOS_ROOT${apiPath}"`)
      expect(bootstrap).toContain(`umount -R "$STEAMOS_ROOT${apiPath}" 2>/dev/null || true`)
    }
    expect(bootstrap).not.toContain('runuser --login')
    expect(bootstrap).not.toContain('--whitelist-environment=')
    expect(hasForbiddenShellWrapper(withoutSteamOsRootBoundary(
      'chroot "$STEAMOS_ROOT" sh -c "pacman -T"',
    ))).toBe(true)
    expect(buildScript).toContain('CLONE_URL=https://github.com/papi-ux/polaris.git')
    expect(buildScript).toContain('CLONE_URL=file:///mnt')
    expect(buildScript).not.toMatch(/CLONE_URL=(?:file:\/\/)?\$\{?SOURCE_ROOT/)
    for (const script of [bootstrap, buildScript]) {
      expect(script).toContain("POLARIS_LOCAL_CANDIDATE_BUILD must be 0 or 1")
    }
  })

  it('hands the SteamOS build the release tag\'s prerelease label and refuses any other', () => {
    const workflow = readSource('.github/workflows/build.yml')
    const steamOs = section(workflow, '  steamos-build:', '  ubuntu-build:')
    const bootstrap = readSource('scripts/ci/run-steamos-build.sh')
    const buildScript = readSource('scripts/ci/build-steamos-package.sh')

    // The lane checks out a commit and never sees the tag, so the label is handed in by name.
    expect(steamOs).toContain('POLARIS_PRERELEASE_LABEL: ${{ needs.resolve-source.outputs.prerelease_label }}')
    expect(steamOs).toContain('--env "POLARIS_PRERELEASE_LABEL=$POLARIS_PRERELEASE_LABEL"')
    // The package is named from the label at configure time, and the inner build has to build the
    // same version, or the package would say beta and the binary would report the release.
    for (const [path, pkgrel] of [
      ['packaging/linux/SteamOS/PKGBUILD', '1'],
      ['packaging/linux/Arch/PKGBUILD', '2'],
    ]) {
      const pkgbuild = readSource(path)
      expect(pkgbuild).toContain(`pkgver=@PROJECT_VERSION@@POLARIS_SUB_VERSION@\npkgrel=${pkgrel}\n`)
      expect(pkgbuild).toContain('export POLARIS_PRERELEASE_LABEL="@POLARIS_PRERELEASE_LABEL@"')
      expect(pkgbuild).toContain('depends=("polaris=$pkgver-$pkgrel")')
    }

    for (const script of [bootstrap, buildScript]) {
      const lines = script.split('\n')
      const guardStart = lines.indexOf('POLARIS_PRERELEASE_LABEL="${POLARIS_PRERELEASE_LABEL-}"')
      const guardEnd = lines.indexOf('fi', guardStart + 1)
      expect(guardStart).toBeGreaterThanOrEqual(0)
      expect(guardEnd).toBeGreaterThan(guardStart)
      expect(lines[guardEnd + 1]).toBe('export POLARIS_PRERELEASE_LABEL')
      const guardScript = lines.slice(guardStart, guardEnd + 1).join('\n')
      // Unset means stable, so a local candidate build needs nothing new.
      for (const [value, expectedStatus] of [
        [undefined, 0], ['', 0], ['beta.3', 0], ['beta.10', 0], ['rc.1', 0],
        ['beta', 1], ['beta.', 1], ['beta.3.1', 1], ['-beta.3', 1], ['alpha.1', 1], ['Beta.3', 1],
        ['beta.3 ', 1], ['beta.3\nrc.1', 1], ['~beta.3', 1],
      ]) {
        const env = { ...process.env }
        if (value === undefined) delete env.POLARIS_PRERELEASE_LABEL
        else env.POLARIS_PRERELEASE_LABEL = value
        const result = spawnSync('bash', ['-c', guardScript], { encoding: 'utf8', env })
        expect(result.status, `unexpected guard status for ${JSON.stringify(value)}`).toBe(expectedStatus)
        if (expectedStatus !== 0) {
          expect(result.stderr).toContain('POLARIS_PRERELEASE_LABEL must be empty, beta.N or rc.N')
        }
      }
    }
  })

  it('downloads and stages each SteamOS release package in release assembly', () => {
    const workflow = readSource('.github/workflows/build.yml')
    const releaseAssetsIndex = workflow.indexOf('  release-assets:')
    expect(releaseAssetsIndex, 'missing release-assets job').toBeGreaterThanOrEqual(0)
    const releaseAssets = workflow.slice(releaseAssetsIndex)
    const needs = section(releaseAssets, '    needs:', '    if:')
    const releases = ['3.8', '3.9']

    expect(needs).toContain('- steamos-build')
    expect(needs).toContain('- steamos-3-9-build')
    for (const release of releases) {
      const download = yamlStepContaining(releaseAssets, `name: Polaris-steamos${release}-package`)
      expect(download).toContain('uses: actions/download-artifact@v8')
      expect(download).toMatch(new RegExp(`^\\s+name: Polaris-steamos${release.replace('.', '\\.')}-package\\s*$`, 'm'))
      expect(download).toMatch(new RegExp(`^\\s+path: release-assets/raw/steamos${release.replace('.', '\\.')}\\s*$`, 'm'))
    }

    const assembly = yamlStepContaining(
      releaseAssets,
      'steamos_packages=(release-assets/raw/steamos3.8/*.pkg.tar.zst)',
    )
    expect(hasForbiddenShellWrapper(assembly), 'release assembly must not import or wrap writer commands').toBe(false)
    expect(hasSensitiveShellShadow(assembly), 'release assembly must not shadow guard or writer commands').toBe(false)
    expect(hasShellDataBlock(assembly), 'release assembly must not satisfy execution contracts through heredoc data').toBe(false)
    const assemblyCommands = normalizedShellCommands(assembly)
    const nullglobCommand = 'shopt -s nullglob'
    // All three packages of each release are required; staging still names each archive explicitly.
    const cardinalityGuard = 'if [ "${#steamos_packages[@]}" -ne 3 ]; then'
    const stagedDirectory = 'release-assets/staged'
    const nullglobIndex = assemblyCommands.indexOf(nullglobCommand)
    const expandedAssemblyCommands = canonicalShellCommands(expandStaticShellVariables(assemblyCommands))
    const assemblyBlockDepths = shellBlockDepths(assemblyCommands)
    const assemblyTrapCommands = shellExecutableOccurrences(canonicalShellCommands(assemblyCommands), 'trap')
    expect(hasDynamicShellExecutable(expandedAssemblyCommands), 'release assembly must not use unresolved dynamic executables').toBe(false)
    expect(hasIndirectShellBinding(expandedAssemblyCommands), 'release assembly must not create indirect shell bindings').toBe(false)
    expect(assemblyTrapCommands, 'release assembly must not defer writer commands through traps').toEqual([])
    const allSteamOsWriterCommands = ['cp', 'mv', 'install', 'rsync', 'ln', 'tar', 'bsdtar', 'pax', 'star', 'unzip', '7z', 'dd', 'cpio', 'mount', 'zstd', 'lz4', 'gzip', 'tee', 'touch', 'truncate']
      .flatMap((executable) => shellExecutableOccurrences(expandedAssemblyCommands, executable))
    const taintedTopLevelSteamOsWriters = allSteamOsWriterCommands
      .filter(({ command, index }) => assemblyBlockDepths[index] === 0
        && (command.includes(dynamicShellValue) || hasPositionalShellExpansion(command)))
    const stagedDirectoryChanges = ['cd', 'pushd']
      .flatMap((executable) => shellExecutableOccurrences(expandedAssemblyCommands, executable))
      .filter(({ command }) => command.includes(stagedDirectory))
    expect(nullglobIndex, 'release assembly must enable nullglob').toBeGreaterThanOrEqual(0)

    let previousCopyIndex = -1
    for (const release of releases) {
      const packageArrayCommand = `steamos_packages=(release-assets/raw/steamos${release}/*.pkg.tar.zst)`
      const stagedBasename = `Polaris-steamos${release}-x86_64.pkg.tar.zst`
      const stagedDestination = `${stagedDirectory}/${stagedBasename}`
      const exactCopy = `cp "release-assets/raw/steamos${release}/${stagedBasename}" "${stagedDestination}"`
      const arrayIndex = assemblyCommands.indexOf(packageArrayCommand)
      const guardIndex = assemblyCommands.indexOf(cardinalityGuard, arrayIndex + 1)
      const guardExitIndex = assemblyCommands.indexOf('exit 1', guardIndex + 1)
      const guardCloseIndex = assemblyCommands.indexOf('fi', guardIndex + 1)
      const copyIndex = assemblyCommands.indexOf(exactCopy)
      const canonicalExactCopy = canonicalShellCommands([exactCopy])[0]
      const steamOsPackageWriters = allSteamOsWriterCommands
        .filter(({ command }) => command.includes(stagedDestination)
          || (command.includes(stagedDirectory) && command.includes(stagedBasename)))
        .map(({ command }) => command)
      const protectedSteamOsArrayBindings = expandedAssemblyCommands
        .filter((command) => isShellArrayBinding(command)
          && (command.includes(stagedDestination)
            || (command.includes(stagedDirectory) && command.includes(stagedBasename))))
      const steamOsRedirectWriters = expandedAssemblyCommands
        .filter((command) => command.includes(stagedDestination) && />/.test(command))

      if (release === releases[0]) {
        expect(arrayIndex, 'the first SteamOS package array must immediately follow nullglob').toBe(nullglobIndex + 1)
      } else {
        expect(arrayIndex, `SteamOS ${release} discovery must follow the previous release's staging`).toBeGreaterThan(previousCopyIndex)
      }
      expect(guardIndex, `SteamOS ${release} cardinality guard must immediately follow its discovery`).toBe(arrayIndex + 1)
      expect(guardExitIndex, 'cardinality mismatch must immediately terminate the assembly').toBe(guardIndex + 1)
      expect(guardCloseIndex, 'cardinality guard must close immediately after its exit').toBe(guardExitIndex + 1)
      expect(copyIndex, `the exact SteamOS ${release} copy must run only after its cardinality validation`).toBe(guardCloseIndex + 1)
      expect(
        [arrayIndex, guardIndex, guardExitIndex, guardCloseIndex, copyIndex].map((index) => assemblyBlockDepths[index]),
        `the SteamOS ${release} cardinality and staging sequence must run at top level`,
      ).toEqual([0, 0, 1, 0, 0])
      expect(steamOsPackageWriters, `cardinality must dominate every resolved SteamOS ${release} artifact writer`).toEqual([canonicalExactCopy])
      expect(protectedSteamOsArrayBindings, 'release assembly must not hide the SteamOS destination in shell arrays').toEqual([])
      expect(steamOsRedirectWriters, 'the staged SteamOS artifact must not be written through redirection').toEqual([])
      previousCopyIndex = copyIndex
    }
    expect(assemblyBlockDepths[nullglobIndex], 'nullglob must be enabled at top level').toBe(0)
    expect(taintedTopLevelSteamOsWriters, 'top-level artifact writers must not depend on branch-sensitive shell state').toEqual([])
    expect(stagedDirectoryChanges, 'release assembly must not change into the staged-artifact directory').toEqual([])
  })

  it('maps CI source prefixes and materializes package strings before path checks', () => {
    const workflow = readSource('.github/workflows/build.yml')
    const ubuntuConfigure = section(workflow, '  ubuntu-build:', '  fedora-rpm-build:')
    const fedoraConfigure = section(workflow, '  fedora-rpm-build:', '  release-assets:')

    for (const [lane, block] of [
      ['Ubuntu', ubuntuConfigure],
      ['Fedora', fedoraConfigure],
    ]) {
      expect(block, `${lane} must remap C source paths`).toContain(
        '"-DCMAKE_C_FLAGS=-ffile-prefix-map=${GITHUB_WORKSPACE}=."',
      )
      expect(block, `${lane} must remap C++ source paths`).toContain(
        '"-DCMAKE_CXX_FLAGS=-ffile-prefix-map=${GITHUB_WORKSPACE}=."',
      )
      expect(block, `${lane} must use the full-consumption checker`).toContain(
        'bash scripts/check-packaged-binary-paths.sh',
      )
      expect(block).not.toMatch(/strings "\$binary"\s*\|\s*grep/)
    }

    expect(fedoraConfigure).toContain('--forbid-native-pipewire-audio')
    expect(ubuntuConfigure).not.toContain('--forbid-native-pipewire-audio')
    expect(workflow.match(/--forbid-native-pipewire-audio/g)).toHaveLength(1)
  })

  it('rejects contaminated strings without the legacy pipefail false negative', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-package-paths-'))
    try {
      const binDir = join(fixture, 'bin')
      const stringsPath = join(binDir, 'strings')
      const dummyBinary = join(fixture, 'polaris')
      const report = join(fixture, 'package-strings.txt')
      mkdirSync(binDir)
      writeFileSync(dummyBinary, 'fixture')
      writeFileSync(
        stringsPath,
        `#!/usr/bin/env bash
printf '/__w/polaris/polaris/src/platform/linux/graphics.cpp:593\\n'
for ((i = 0; i < 50000; i++)); do
  printf 'safe-symbol-%s\\n' "$i"
done
`,
      )
      chmodSync(stringsPath, 0o755)

      const env = { ...process.env, PATH: `${binDir}:${process.env.PATH}` }
      const legacy = spawnSync(
        'bash',
        [
          '-c',
          `set -o pipefail
if strings "$1" | grep -Eq '/__w/|src_assets/.*/assets/shaders'; then
  exit 0
fi
exit 42`,
          'legacy-check',
          dummyBinary,
        ],
        { encoding: 'utf8', env },
      )
      expect(legacy.status, `legacy stderr: ${legacy.stderr}`).toBe(42)

      const contaminated = spawnSync(
        'bash',
        ['scripts/check-packaged-binary-paths.sh', dummyBinary, report],
        { encoding: 'utf8', env },
      )
      expect(contaminated.status, `checker stderr: ${contaminated.stderr}`).toBe(1)
      expect(contaminated.stderr).toContain('forbidden build/source path')

      writeFileSync(
        stringsPath,
        `#!/usr/bin/env bash
printf '/usr/share/polaris/shaders/opengl\\n'
printf 'portal: PipeWire format negotiated: \\n'
printf 'safe-symbol\\n'
`,
      )
      const safe = spawnSync(
        'bash',
        ['scripts/check-packaged-binary-paths.sh', dummyBinary, report],
        { encoding: 'utf8', env },
      )
      expect(safe.status, `checker stderr: ${safe.stderr}`).toBe(0)
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })

  it('rejects packaged binaries without portal capture support', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-package-portal-'))
    try {
      const binDir = join(fixture, 'bin')
      const stringsPath = join(binDir, 'strings')
      const dummyBinary = join(fixture, 'polaris')
      const report = join(fixture, 'package-strings.txt')
      mkdirSync(binDir)
      writeFileSync(dummyBinary, 'fixture')
      writeFileSync(stringsPath, '#!/usr/bin/env bash\nprintf \'safe-symbol\\n\'\n')
      chmodSync(stringsPath, 0o755)

      const env = { ...process.env, PATH: `${binDir}:${process.env.PATH}` }
      const result = spawnSync(
        'bash',
        ['scripts/check-packaged-binary-paths.sh', dummyBinary, report],
        { encoding: 'utf8', env },
      )

      expect(result.status, `checker stderr: ${result.stderr}`).toBe(1)
      expect(result.stderr).toContain('does not contain XDG Desktop Portal capture support')
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })

  it('fails closed when grep cannot scan the materialized report', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-package-paths-'))
    try {
      const binDir = join(fixture, 'bin')
      const stringsPath = join(binDir, 'strings')
      const grepPath = join(binDir, 'grep')
      const dummyBinary = join(fixture, 'polaris')
      const report = join(fixture, 'package-strings.txt')
      mkdirSync(binDir)
      writeFileSync(dummyBinary, 'fixture')
      writeFileSync(stringsPath, '#!/usr/bin/env bash\nprintf \'safe-symbol\\n\'\n')
      writeFileSync(grepPath, '#!/usr/bin/env bash\nexit 2\n')
      chmodSync(stringsPath, 0o755)
      chmodSync(grepPath, 0o755)

      const env = { ...process.env, PATH: `${binDir}:${process.env.PATH}` }
      const result = spawnSync(
        'bash',
        ['scripts/check-packaged-binary-paths.sh', dummyBinary, report],
        { encoding: 'utf8', env },
      )

      expect(result.status, `checker stderr: ${result.stderr}`).toBe(2)
      expect(result.stderr).toContain('Failed to scan packaged Polaris binary strings')
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })

  it('fails closed when the native PipeWire audio marker scan errors', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-package-native-audio-scan-'))
    try {
      const binDir = join(fixture, 'bin')
      const stringsPath = join(binDir, 'strings')
      const grepPath = join(binDir, 'grep')
      const dummyBinary = join(fixture, 'polaris')
      const report = join(fixture, 'package-strings.txt')
      mkdirSync(binDir)
      writeFileSync(dummyBinary, 'fixture')
      writeFileSync(
        stringsPath,
        `#!/usr/bin/env bash
printf 'portal: PipeWire format negotiated: \\n'
printf 'safe-symbol\\n'
`,
      )
      writeFileSync(
        grepPath,
        `#!/usr/bin/env bash
if [ "$1" = "-Fq" ] && [ "$2" = "PipeWire detected, will prefer native PipeWire for audio capture" ]; then
  exit 2
fi
exec "$REAL_GREP" "$@"
`,
      )
      chmodSync(stringsPath, 0o755)
      chmodSync(grepPath, 0o755)

      const realGrep = spawnSync('bash', ['-c', 'command -v grep'], { encoding: 'utf8' }).stdout.trim()
      const env = {
        ...process.env,
        PATH: `${binDir}:${process.env.PATH}`,
        REAL_GREP: realGrep,
      }
      const result = spawnSync(
        'bash',
        [
          'scripts/check-packaged-binary-paths.sh',
          dummyBinary,
          report,
          '--forbid-native-pipewire-audio',
        ],
        { encoding: 'utf8', env },
      )

      expect(result.status, `checker stderr: ${result.stderr}`).toBe(2)
      expect(result.stderr).toContain('Failed to scan for native PipeWire audio support')
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })

  it('rejects native PipeWire audio support when the Fedora policy forbids it', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-package-native-audio-'))
    try {
      const binDir = join(fixture, 'bin')
      const stringsPath = join(binDir, 'strings')
      const dummyBinary = join(fixture, 'polaris')
      const report = join(fixture, 'package-strings.txt')
      mkdirSync(binDir)
      writeFileSync(dummyBinary, 'fixture')
      writeFileSync(
        stringsPath,
        `#!/usr/bin/env bash
printf 'portal: PipeWire format negotiated: \\n'
printf 'PipeWire detected, will prefer native PipeWire for audio capture\\n'
`,
      )
      chmodSync(stringsPath, 0o755)

      const env = { ...process.env, PATH: `${binDir}:${process.env.PATH}` }
      const result = spawnSync(
        'bash',
        [
          'scripts/check-packaged-binary-paths.sh',
          dummyBinary,
          report,
          '--forbid-native-pipewire-audio',
        ],
        { encoding: 'utf8', env },
      )

      expect(result.status, `checker stderr: ${result.stderr}`).toBe(1)
      expect(result.stderr).toContain('unexpectedly contains native PipeWire audio support')
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })

  it('rejects aliased binary and report paths before truncating the binary', () => {
    const fixture = mkdtempSync(join(tmpdir(), 'polaris-package-paths-'))
    try {
      const binDir = join(fixture, 'bin')
      const stringsPath = join(binDir, 'strings')
      const dummyBinary = join(fixture, 'polaris')
      mkdirSync(binDir)
      writeFileSync(dummyBinary, 'fixture')
      writeFileSync(stringsPath, '#!/usr/bin/env bash\nprintf \'safe-symbol\\n\'\n')
      chmodSync(stringsPath, 0o755)

      const env = { ...process.env, PATH: `${binDir}:${process.env.PATH}` }
      const result = spawnSync(
        'bash',
        ['scripts/check-packaged-binary-paths.sh', dummyBinary, dummyBinary],
        { encoding: 'utf8', env },
      )

      expect(result.status, `checker stderr: ${result.stderr}`).toBe(2)
      expect(result.stderr).toContain('Binary and report must be different files')
      expect(readFileSync(dummyBinary, 'utf8')).toBe('fixture')
    } finally {
      rmSync(fixture, { force: true, recursive: true })
    }
  })
})

describe('Linux desktop entry and tray icons', () => {
  const images = 'src_assets/common/assets/web/public/images'
  const states = ['playing', 'pausing', 'locked']

  it('names the icon the package installs in the desktop entry and its terminal action', () => {
    // The template's variable was never set, so every package but openSUSE shipped `Icon=`.
    const entry = readSource('packaging/linux/dev.polaris-stream.app.Polaris.desktop')
    expect([...entry.matchAll(/^Icon=(.*)$/gm)].map((match) => match[1])).toEqual(['@POLARIS_DESKTOP_ICON@', '@POLARIS_DESKTOP_ICON@'])
    expect(readSource('cmake/prep/options.cmake')).toMatch(/^set\(POLARIS_DESKTOP_ICON "polaris"\s*\n\s*CACHE STRING /m)
    expect(readSource('cmake/packaging/linux.cmake')).toMatch(
      /install\(FILES "\$\{CMAKE_SOURCE_DIR\}\/polaris\.svg"\s*\n\s*DESTINATION "\$\{CMAKE_INSTALL_DATAROOTDIR\}\/icons\/hicolor\/scalable\/apps"\)/
    )
    expect(readSource('packaging/linux/AppImage/dev.polaris-stream.app.Polaris.desktop')).toMatch(/^Icon=polaris$/m)
  })

  it('gives each tray state its own icon over the unchanged logo', () => {
    const logo = readSource('polaris.svg')
    const logoPaths = [...logo.matchAll(/\sd="([^"]+)"/g)].map((match) => match[1])
    expect(logoPaths.length).toBeGreaterThan(5)
    expect(readSource(`${images}/logo-polaris.svg`), 'the idle tray icon is the plain logo').toBe(logo)

    const icons = Object.fromEntries(states.map((state) => [state, readSource(`${images}/polaris-${state}.svg`)]))
    expect(new Set([logo, ...Object.values(icons)]).size, 'idle, playing, pausing and locked must look different').toBe(4)
    for (const [state, svg] of Object.entries(icons)) {
      expect(svg).toContain('viewBox="0 0 713.3 649.6"')
      for (const path of logoPaths) {
        expect(svg.includes(`d="${path}"`), `polaris-${state}.svg no longer carries the logo; rerun scripts/icons/generate-tray-icons.py`).toBe(true)
      }
      // Plasma's tray renders icons given by path through Qt SVG: presentation attributes only.
      expect(svg).not.toMatch(/<mask|<clipPath|<style|class=/)
    }

    const tray = section(readSource('src/system_tray.cpp'), '#elif defined(__linux__)', '#elif defined(__APPLE__)')
    expect(tray).toContain('#define TRAY_ICON WEB_DIR "images/logo-polaris.svg"')
    for (const state of states) expect(tray).toContain(`#define TRAY_ICON_${state.toUpperCase()} WEB_DIR "images/polaris-${state}.svg"`)

    const linux = readSource('cmake/packaging/linux.cmake')
    for (const state of states) expect(linux).toContain(`common/assets/web/public/images/polaris-${state}.svg"`)
  })

  it('publishes the runtime of the launcher family it was asked for', () => {
    // The publish operation was written when Steam was the only runtime, and it looked for
    // */steam/<variant> in the artifact whatever family it was told to publish. A Heroic run
    // failed closed on a missing directory rather than publishing Steam's bytes to the Heroic
    // repository, but no launcher but Steam could be published at all.
    const workflow = readSource('.github/workflows/multiseat-publish.yml')
    const steps = workflow.slice(workflow.indexOf('    steps:'))
    expect(steps).toContain('-path "*/${{ inputs.profile }}/${{ inputs.variant }}"')
    expect(steps).toContain('tag="${{ inputs.profile }}-${{ inputs.variant }}-${REVISION:0:12}"')
    expect(steps).toContain('name: runtime-candidate-${{ inputs.profile }}-${{ inputs.variant }}-${{ inputs.source_revision }}')
    expect(steps, 'no step may name one launcher family').not.toMatch(/\b(steam|heroic|lutris|gamescope)[-/]/)
  })
})

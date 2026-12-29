import {agentEmit} from './agent.ts'
import type {DeployEvent} from './session.ts'

/** Emit what a deploy did to, or found about, the env vars as NDJSON. Other
 *  events, and a comparison that found no difference, emit nothing. */
export function emitEnvEvent(event: DeployEvent): void {
  if (event.type === 'env_changed') agentEmit({...event})
  else if (event.type === 'env_diff' && Object.values(event.diff).some((keys) => keys.length > 0)) {
    agentEmit({type: 'env_diff', ...event.diff})
  }
}

/**
 * Format a DeployEvent as a single-line progress string, or null if the
 * event should not produce a log line (e.g. `checking` is emitted per file
 * and is too chatty for a typical TTY log).
 */
export function formatDeployEvent(event: DeployEvent): string | null {
  switch (event.type) {
    case 'connecting':
      return 'Waiting for device…'
    case 'checking':
      return null
    case 'uploading':
      return `Uploading [${event.index + 1}/${event.total}] ${event.file}`
    case 'uploading_build':
      return 'Uploading tarball…'
    case 'env_changed': {
      const parts: string[] = []
      for (const k of event.changed) parts.push(`+${k}`)
      for (const k of event.removed) parts.push(`-${k}`)
      return `Env updated: ${parts.join(' ')}`
    }
    // Printed by the command, which knows how to copy the variables.
    case 'env_diff':
      return null
    case 'restarting':
      return 'Restarting device…'
    case 'installing':
      return 'Installing…'
    case 'complete':
      // Keep this command-neutral: a "press Ctrl+R" hint only makes sense
      // for the interactive dev REPL — `mikro test`, `mikro deploy`, and
      // `mikro sim deploy` use this same formatter. Dev can render its own
      // hint via the REPL UI if it wants.
      return event.deployed ? null : 'No changes.'
  }
}

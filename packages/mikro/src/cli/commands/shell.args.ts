import {command, constant, message, or} from '@optique/core'
import {object} from '@optique/core/constructs'
import {argument} from '@optique/core/primitives'
import {choice} from '@optique/core/valueparser'

const installArgs = command('install', object({subcommand: constant('install' as const)}), {
  description: message`Install or update ~/.local/bin/mikro`,
})

const initArgs = command(
  'init',
  object({
    subcommand: constant('init' as const),
    shell: argument(choice(['bash', 'zsh', 'fish'], {metavar: 'SHELL'})),
  }),
  {
    description: message`Print the setup a shell runs at startup: ~/.local/bin on the PATH, and completion`,
  },
)

const dismissArgs = command('dismiss', object({subcommand: constant('dismiss' as const)}), {
  description: message`Stop the tip that suggests \`mikro shell install\``,
})

export const args = command(
  'shell',
  object({
    action: constant('shell'),
    sub: or(installArgs, initArgs, dismissArgs),
  }),
  {
    description: message`Set up a \`mikro\` shell command that runs the current project's mikro`,
  },
)

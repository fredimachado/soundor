import { existsSync } from 'node:fs';
import { dirname, isAbsolute, resolve } from 'node:path';

import { outro } from '@clack/prompts';
import {
  ConfigError,
  parseConfig,
  resolveRuntime,
  runPhase,
} from '@soundor/config';
import {
  createCodegenSink,
  createConsoleLogger,
  createNodeFileSystem,
  createProjectPaths,
  rootFromConfigPath,
  isSoundorError,
  SoundorError,
  type SoundorErrorCode,
} from '@soundor/core';
import { defineCommand } from 'citty';

import { libraryBuildContext } from '../library/cargo';
import { bundleUi } from '../ui/bundle';
import { runGen } from './gen';

const CONFIG_FILENAME = 'soundor.config.ts';

export interface RunBuildOptions {
  cwd?: string;
  configPath?: string;
  runtime?: string;
  target?: string;
  /** A Debug build with DevTools, for tests, instead of a release. */
  debug?: boolean;
  /** Where the output goes, from `cwd`, instead of `.soundor/`. */
  out?: string;
}

export type RunBuildRuntimeStatus = 'built' | 'failed';

export interface RunBuildRuntimeResult {
  readonly runtime: string;
  readonly status: RunBuildRuntimeStatus;
  readonly error?: unknown;
}

export interface RunBuildResult {
  readonly runtimes: RunBuildRuntimeResult[];
}

export class BuildFailedError extends SoundorError {
  readonly results: RunBuildRuntimeResult[];

  constructor(results: readonly RunBuildRuntimeResult[]) {
    const failures = results.filter((result) => result.status === 'failed');
    super(formatBuildFailureMessage(results), {
      code: aggregateFailureCode(failures),
      issues: failures.map((failure) => ({
        path: `runtimes.${failure.runtime}`,
        message: errorMessage(failure.error),
      })),
    });
    this.name = 'BuildFailedError';
    this.results = [...results];
  }
}

export async function runBuild(
  options: RunBuildOptions = {},
): Promise<RunBuildResult> {
  const cwd = options.cwd ?? process.cwd();
  const configPath = resolveConfigPath(cwd, options.configPath);
  const root = rootFromConfigPath(configPath);
  const debug = options.debug === true;
  const target = options.target;
  if (target !== undefined && target !== 'standalone')
    throw new ConfigError('validation', 'Expected --target standalone');
  if (target && debug)
    throw new ConfigError(
      'validation',
      '--target standalone requires a release build',
    );
  if (
    !target &&
    options.runtime === undefined &&
    (debug || options.out !== undefined)
  )
    throw new ConfigError(
      'validation',
      `${debug ? '--debug' : '--out'} needs a runtime: soundor build vst3 ${debug ? '--debug' : '--out <dir>'}`,
    );
  const config = await parseConfig({ path: configPath });
  if (
    debug &&
    resolveRuntime(config, options.runtime!).runtime.capabilities?.devtools ===
      undefined
  )
    throw new ConfigError(
      'validation',
      `The ${options.runtime} runtime has no debug build: --debug is for runtimes with DevTools`,
    );
  const mode = debug ? 'debug' : 'production';
  // Every runtime is resolved, and its compatibility checked, before anything
  // is generated or bundled.
  let resolvedRuntimes = (
    options.runtime ? [options.runtime] : config.runtimes.map(({ id }) => id)
  ).map((id) => resolveRuntime(config, id));
  if (target) {
    resolvedRuntimes = resolvedRuntimes.filter(
      ({ runtime }) => runtime.capabilities?.standalone === true,
    );
    if (resolvedRuntimes.length !== 1)
      throw new ConfigError(
        'validation',
        resolvedRuntimes.length
          ? 'Select one runtime for --target standalone'
          : 'No selected runtime supports --target standalone. Configure vst3Runtime() with standalone support.',
      );
  }
  const runtimeIds = resolvedRuntimes.map((resolved) => resolved.config.id);

  await runGen({ cwd, configPath, mode, runtimeIds });

  const fs = createNodeFileSystem(root);
  const logger = createConsoleLogger('soundor');
  const results: RunBuildRuntimeResult[] = [];

  // One bundle of the plugin UI, shared by every runtime. A debug build's is
  // its own: `soundor dev` may be using the development one.
  const bundle = await bundleUi({
    root,
    mode: debug ? 'development' : 'production',
    env: config.env,
    outDir: resolve(
      root,
      '.soundor',
      'ui',
      debug ? 'debug-build' : 'production',
    ),
  });
  if (bundle !== undefined) {
    logger.info(
      `Bundled the UI (${bundle.assets.length} asset${bundle.assets.length === 1 ? '' : 's'}) -> ${bundle.dir}`,
    );
  }

  for (const resolved of resolvedRuntimes) {
    const runtimeEntry = resolved.config;
    try {
      const paths = createProjectPaths({
        root,
        config: configPath,
        runtimeId: runtimeEntry.id,
      });
      // Never beside a release: a build with DevTools is not for shipping.
      let dist = paths.dist;
      if (options.out !== undefined) dist = resolve(cwd, options.out);
      else if (debug)
        dist = resolve(root, '.soundor', 'debug', runtimeEntry.id);
      else if (target) dist = resolve(root, '.soundor', 'dist', target);

      await runPhase(resolved, 'build', config, {
        paths: { ...paths, dist },
        ...(target ? { target } : {}),
        fs,
        logger: logger.child(runtimeEntry.id),
        codegen: createCodegenSink(),
        mode,
        ui: bundle && {
          dir: bundle.dir,
          module: bundle.module,
        },
        lib: libraryBuildContext(root, logger.child(runtimeEntry.id)),
      });
      results.push({ runtime: runtimeEntry.id, status: 'built' });
    } catch (error) {
      results.push({ runtime: runtimeEntry.id, status: 'failed', error });
    }
  }

  if (results.some((result) => result.status === 'failed')) {
    throw new BuildFailedError(results);
  }

  return { runtimes: results };
}

export const buildCommand = defineCommand({
  meta: {
    name: 'build',
    description:
      'Produce production-ready artifacts, or a debug build for tests',
  },
  args: {
    runtime: {
      type: 'positional',
      description: 'Runtime to build (builds all if omitted)',
      required: false,
    },
    target: {
      type: 'string',
      description: 'Package a standalone desktop player (--target standalone)',
    },
    config: {
      type: 'string',
      description: 'Path to soundor.config.ts',
    },
    debug: {
      type: 'boolean',
      description:
        'A Debug build with DevTools, for tests; never ship it (needs a runtime)',
    },
    out: {
      type: 'string',
      description:
        'Where the output goes, instead of .soundor/ (needs a runtime or target)',
    },
  },
  async run({ args }) {
    const runtime =
      typeof args['runtime'] === 'string' ? args['runtime'] : undefined;
    const target =
      typeof args['target'] === 'string' ? args['target'] : undefined;
    console.info(`Building: ${target ?? runtime ?? 'all runtimes'}`);
    const result = await runBuild({
      runtime,
      target,
      configPath:
        typeof args['config'] === 'string' ? args['config'] : undefined,
      debug: args['debug'] === true,
      out: typeof args['out'] === 'string' ? args['out'] : undefined,
    });
    outro(formatRunBuildResult(result));
  },
});

export function formatRunBuildResult(result: RunBuildResult): string {
  const lines = ['Build summary'];
  for (const runtime of result.runtimes) {
    lines.push(`${runtime.status} ${runtime.runtime}`);
  }
  return lines.join('\n');
}

function aggregateFailureCode(
  failures: readonly RunBuildRuntimeResult[],
): SoundorErrorCode {
  if (
    failures.length > 0 &&
    failures.every(
      // A runtime throws from its own copy of @soundor/core.
      (failure) => isSoundorError(failure.error, 'ENV'),
    )
  ) {
    return 'ENV';
  }
  return 'RUNTIME';
}

function errorMessage(error: unknown): string {
  if (error instanceof Error) return error.message;
  return 'runtime build failed';
}

function formatBuildFailureMessage(
  results: readonly RunBuildRuntimeResult[],
): string {
  const failures = results.filter((result) => result.status === 'failed');
  return [
    `Build failed for ${failures.map((failure) => failure.runtime).join(', ')}.`,
    'Build summary',
    ...results.map((result) =>
      result.status === 'built'
        ? `built ${result.runtime}`
        : `failed ${result.runtime}: ${errorMessage(result.error)}`,
    ),
  ].join('\n');
}

export function resolveConfigPath(cwd: string, configPath?: string): string {
  if (configPath === undefined) return locateConfig(cwd);
  return isAbsolute(configPath) ? configPath : resolve(cwd, configPath);
}

function locateConfig(cwd: string): string {
  let dir = resolve(cwd);
  for (;;) {
    const candidate = resolve(dir, CONFIG_FILENAME);
    if (existsSync(candidate)) return candidate;
    const parent = dirname(dir);
    if (parent === dir) break;
    dir = parent;
  }
  throw new ConfigError(
    'not-found',
    `Could not find ${CONFIG_FILENAME} in ${resolve(cwd)} or any parent directory.`,
  );
}

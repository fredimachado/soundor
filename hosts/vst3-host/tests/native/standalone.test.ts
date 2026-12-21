// Optional Windows packaging smoke test. The fixture must be trusted: --check
// loads its processor, but never opens the editor or an audio device.
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readdirSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

import { toolEnvironment } from '@soundor/native-toolchain';
import { expect, test } from 'vitest';

import { packageStandalone } from '../../src/index.ts';

for (const [debug, fixture] of [
  [false, process.env.SOUNDOR_TEST_STANDALONE_VST3],
  [true, process.env.SOUNDOR_TEST_DEBUG_STANDALONE_VST3],
] as const) {
  const name = debug ? 'Test Player Debug' : 'Test Player';
  test.skipIf(process.platform !== 'win32' || !fixture)(
    `packages and reloads ${name} from a portable ZIP`,
    async () => {
      const out = mkdtempSync(join(tmpdir(), 'Soundor player é-'));
      try {
        await packageStandalone({
          bundle: resolve(fixture!),
          build: resolve(
            debug ? 'build/debug-player-test' : 'build/standalone-test',
          ),
          debug,
          out,
          name: 'Test Player',
          toolbar: false,
          bufferSize: 64,
        });
        const releases = readdirSync(out);
        expect(releases).toHaveLength(1);
        const archive = join(out, releases[0]!, `${name}.zip`);
        const extract = spawnSync('cmake', ['-E', 'tar', 'xf', archive], {
          cwd: out,
          env: toolEnvironment(process.env),
          encoding: 'utf8',
        });
        expect(extract.status, extract.error?.message ?? extract.stderr).toBe(
          0,
        );
        const app = join(out, name);
        const binary = join(app, `${name}.vst3`, 'Contents', 'x86_64-win');
        expect(readdirSync(binary)).toContain(`${name}.vst3`);
        expect(
          readdirSync(binary).some((file) => /[.](exp|lib|pdb)$/i.test(file)),
        ).toBe(false);
        const licenses = readdirSync(join(app, 'licenses'));
        const expectedLicenses = debug
          ? ['vst3sdk', 'imgui', 'inter', 'sdl', 'miniaudio', 'Soundor.txt']
          : [
              'ASIO.txt',
              'ASIO-common.txt',
              'VST3.txt',
              'Soundor.txt',
              'PortAudio.txt',
            ];
        expect(licenses.sort()).toEqual(expectedLicenses.sort());
        expect(existsSync(join(app, 'DEBUG.txt'))).toBe(debug);
        expect(existsSync(join(app, 'NOTICE.md'))).toBe(debug);
        expect(existsSync(join(app, 'NOTICES.txt'))).toBe(!debug);
        const profile = join(out, 'profile');
        const check = spawnSync(join(app, `${name}.exe`), ['--check'], {
          cwd: out,
          env: { ...process.env, LOCALAPPDATA: profile, APPDATA: profile },
          timeout: 30000,
        });
        expect(check.status, check.error?.message).toBe(0);
        expect(existsSync(join(profile, 'Soundor', name, 'asio-v1.json'))).toBe(
          false,
        );
      } finally {
        rmSync(out, { recursive: true, force: true });
      }
    },
    600000,
  );
}

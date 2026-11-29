import { execFileSync } from "node:child_process";
import { existsSync, readdirSync, readlinkSync, rmSync } from "node:fs";
import { homedir } from "node:os";
import { join, resolve } from "node:path";
import { bundleId, config, extensionDistFolder } from "./manifest";
import {
	copyDir,
	error,
	extensionsFolder,
	isDev,
	isMac,
	isWindows,
	makeLink,
	processExecError,
	progress,
} from "./utils";

const deployFolder = join(extensionsFolder(), bundleId);

function cepVersionFromPlist(plist: string): string | undefined {
	try {
		const version = execFileSync(
			"/usr/libexec/PlistBuddy",
			["-c", "Print :CFBundleShortVersionString", plist],
			{ encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] },
		).trim();
		const major = version.split(".")[0];
		return /^\d+$/.test(major) ? major : undefined;
	} catch {
		return undefined;
	}
}

function installedCepVersions(): string[] {
	if (!isMac) return [];

	const versions = new Set<string>();
	for (const applicationsRoot of ["/Applications", join(homedir(), "Applications")]) {
		if (!existsSync(applicationsRoot)) continue;

		for (const name of readdirSync(applicationsRoot)) {
			if (!name.startsWith("Adobe Animate")) continue;

			const plist = join(
				applicationsRoot,
				name,
				"Contents/MacOS/CEPHtmlEngine.app/Contents/Info.plist",
			);
			if (!existsSync(plist)) continue;

			const version = cepVersionFromPlist(plist);
			if (version) versions.add(version);
		}
	}

	return [...versions];
}

function existingCepVersions(): string[] {
	if (!isMac) return [];

	try {
		const domains = execFileSync("defaults", ["domains"], {
			encoding: "utf8",
			stdio: ["ignore", "pipe", "ignore"],
		});
		return domains
			.split(",")
			.map((domain) => /^com\.adobe\.CSXS\.(\d+)$/.exec(domain.trim())?.[1])
			.filter((version): version is string => Boolean(version));
	} catch {
		return [];
	}
}

function debugModeVersions(): string[] {
	const versions = new Set<string>([
		config.cep_version.split(".")[0],
		...existingCepVersions(),
		...installedCepVersions(),
	]);
	return [...versions]
		.filter((version) => /^\d+$/.test(version))
		.sort((a, b) => Number(a) - Number(b));
}

export function deploy() {
	progress(`DEPLOY for ${isDev ? "Development" : "Production"}`, "blue");

	progress("Cleaning deploy target");

	try {
		rmSync(deployFolder, { recursive: true, force: true });
	} catch (err) {
		error(err as any);
	}

	if (isDev) {
		try {
			if (isWindows) {
				// const subkey = `Software\\Adobe\\CSXS.${csxsVersion}`;
				// winreg.createKeySafe(winreg.HKEY.HKEY_CURRENT_USER, subkey);
				// winreg.setValueSafe(winreg.HKEY.HKEY_CURRENT_USER, subkey, "PlayerDebugMode", winreg.RegistryValueType.REG_SZ, "1");
			} else {
				const versions = debugModeVersions();
				progress(`PlayerDebug for CEP ${versions.join(", ")} patching`);
				for (const version of versions) {
					const domain = `com.adobe.CSXS.${version}`;
					execFileSync("defaults", ["write", domain, "PlayerDebugMode", "1"], {
						stdio: [0, 1, 2],
					});
					execFileSync("defaults", ["write", domain, "LogLevel", "6"], {
						stdio: [0, 1, 2],
					});
				}
			}
		} catch (err) {
			processExecError(err as any);
		}

		progress("Creating symlink into extensions folder");

		try {
			makeLink(extensionDistFolder, deployFolder);
			if (resolve(readlinkSync(deployFolder)) !== resolve(extensionDistFolder)) {
				throw new Error(
					`Debug deploy link points to "${readlinkSync(deployFolder)}", expected "${extensionDistFolder}"`,
				);
			}
		} catch (err) {
			error(err as any);
		}
	} else {
		progress("Copying into extensions folder");
		try {
			copyDir(extensionDistFolder, deployFolder);
		} catch (err) {
			error(err as any);
		}
	}
}

if (require.main === module) {
	deploy();
}

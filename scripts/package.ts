import { execFileSync } from "node:child_process";
import { copyFileSync, existsSync, mkdirSync, writeFileSync } from "node:fs";
import { join as joinPath } from "node:path";
import { basename, join, relative } from "node:path/posix";
import { cwd } from "node:process";
import { version } from "../package.json";
import cert from "./cert";
import {
	bundleId,
	config,
	extensionDistFolder,
	packageFolder,
} from "./manifest";
import type {
	BaseExtension,
	CommandExtension,
	Extension,
	NativeExtension,
} from "./manifest/interfaces";
import { isWindows, log, progress, removeDirs, runCommand } from "./utils";

function buildExtensionPackage(
	output_package: string,
	additional_args: string[] = [],
) {
	const rebuild_package =
		process.argv.indexOf("--raw-package") == -1 ||
		!existsSync(extensionDistFolder);

	if (rebuild_package) {
		if (existsSync(extensionDistFolder)) {
			removeDirs(extensionDistFolder);
		}
	}

	if (rebuild_package) {
		log(`Building production build for package...`);
		runCommand("pnpm", ["run", "build:prod", ...additional_args]);
	}

	const cwdDir = joinPath(__dirname, "zxp", process.platform);
	const zxpCmd = joinPath(cwdDir, isWindows ? "ZXPSignCmd.exe" : "ZXPSignCmd");
	const certPath = join(process.cwd(), "cert.p12");
	const certPassword = process.env.ZXP_CERT_PASSWORD || cert.password;

	if (!existsSync(certPath)) {
		execFileSync(
			zxpCmd,
			[
				"-selfSignedCert",
				cert.countryCode,
				cert.province,
				cert.organization,
				bundleId,
				certPassword,
				certPath,
			],
			{ cwd: cwdDir, stdio: [0, 1, 2] },
		);
	}

	execFileSync(
		zxpCmd,
		["-sign", extensionDistFolder, output_package, certPath, certPassword],
		{ cwd: cwdDir, stdio: [0, 1, 2] },
	);

	log(`Package saved to ${output_package}`);

	removeDirs(join(extensionDistFolder, bundleId));
}

if (existsSync(packageFolder)) {
	removeDirs(packageFolder);
	mkdirSync(packageFolder, { recursive: true });
}

// Copying installer runtime
runCommand(
	"pnpm",
	["build", packageFolder],
	join(cwd(), "packages", "installer"),
);

const packageDistFolder = join(packageFolder, "packages");
const packageCommandsFolder = join(packageDistFolder, "commands");
mkdirSync(packageDistFolder, { recursive: true });
mkdirSync(packageCommandsFolder, { recursive: true });

// Building extension
interface ExtensionVariants {
	name: string;
	featureSet: string;
}

const defaultVariant = {
	name: "",
	featureSet: "Default",
};

const windowsVariants: ExtensionVariants[] = [
	{
		name: "avx2",
		featureSet: "avx2",
	},
	{
		name: "sse4.1",
		featureSet: "sse41",
	},
	defaultVariant,
];

const packageManifest: any = {
	name: bundleId,
	version: version,
	extensions: [],
};

function createCommand(name: string, extension: CommandExtension) {
	const scriptName = basename(extension.path);
	const scriptDist = join(packageCommandsFolder, scriptName);
	copyFileSync(extension.path, scriptDist);

	packageManifest.extensions.push({
		type: "command",
		name: name,
		path: relative(packageFolder, scriptDist),
		install: `${scripInstallName}/${scriptName}`,
	});
}

function createBaseExtension(name: string, extension: BaseExtension) {
	const useFeatureSets =
		extension.type == "native" && (extension as NativeExtension).useFeatureSets;
	const targetVariants =
		isWindows && useFeatureSets ? windowsVariants : [defaultVariant];

	if (useFeatureSets && isWindows) {
		progress(
			`Building feature sets: ${targetVariants
				.map((set) => {
					return set.name || "Default";
				})
				.join(", ")}`,
		);
	}

	for (const variant of targetVariants) {
		const package_name = [bundleId, version, variant.name]
			.filter((value) => {
				return value && value != "";
			})
			.join("-");

		const extensionPackagePath = join(packageDistFolder, `${package_name}.zxp`);
		buildExtensionPackage(extensionPackagePath, [
			`--cpuf=${variant.featureSet}`,
		]);

		const extensionManifest: any = {
			type: "extension",
			name: name,
			path: relative(packageFolder, extensionPackagePath),
			install: bundleId,
		};

		if (variant.name !== "") {
			extensionManifest.condition = `cpuf:${variant.featureSet}`;
			extensionManifest.variant_name = variant.name;
		}

		packageManifest.extensions.push(extensionManifest);
	}
}

function createExtension(name: string, extension: Extension) {
	switch (extension.type) {
		case "native": {
			createBaseExtension(name, extension);
			break;
		}
		case "command": {
			createCommand(name, extension as CommandExtension);
			break;
		}
	}
}

const scripInstallName = config.organization_name
	? config.organization_name
	: config.organization;

for (const extensionName of Object.keys(config.extensions)) {
	const extension = config.extensions[extensionName];
	createExtension(extensionName, extension);
}

writeFileSync(
	join(packageFolder, "manifest.json"),
	JSON.stringify(packageManifest),
);

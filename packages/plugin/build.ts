import { execFileSync } from "node:child_process";
import {
	existsSync,
	mkdirSync,
	readlinkSync,
	rmSync,
	writeFileSync,
} from "node:fs";
import { join, resolve } from "node:path";
import { getCmakePath } from "../../scripts/tools";
import {
	copyDir,
	isMac,
	isWindows,
	log,
	makeLink,
	progress,
	removeFiles,
} from "../../scripts/utils";
import { normalizeCpuFeature } from "./cpu-features";
import { version } from "./package.json";

if (!isWindows && !isMac) {
	throw new Error("Unsupported platform");
}

const args = process.argv;
const isDev = args[2] == "development";
const outputPath = args[3];
mkdirSync(outputPath, { recursive: true });

const isFresh = args.indexOf("--fresh") != -1;

let cpuFeature = normalizeCpuFeature();
for (const arg of args) {
	if (arg.startsWith("--cpuf=")) {
		cpuFeature = normalizeCpuFeature(arg.split("=")[1]);
		break;
	}
}

const libPath = join(outputPath, "lib");
mkdirSync(libPath, { recursive: true });

const activeConfiguration = isDev ? "Debug" : "Release";

const publisherName = "SupercellSWF";
const publisherId = "org.scWorkshop.SupercellSWF.Publisher";
const publisherUi = "org.scWorkshop.SupercellSWF.PublishSettings";

const doctypeName = "SupercellSWF";
const doctypeId = "org.scWorkshop.SupercellSWF";

const assetsFolder = "resources";

const buildDirectory = join(__dirname, isDev ? "build" : "build-release");
const outputDirectory = join(libPath, isWindows ? "win" : "mac");
const binaryDirName = "animate_bin";
const binaryDirectory = join(
	buildDirectory,
	binaryDirName,
	activeConfiguration,
);

const [MAJOR, MINOR, MAINTENANCE] = version.split(".");

const CmakeFlagsList: string[] = [
	`-DBUILD_SHARED_LIBS=${isDev ? "ON" : "OFF"}`, // Build static lib for Release
	...(isDev || !isFresh ? [] : ["--fresh"]), // full reconfigure on fresh release builds
	...(isMac ? ["-G", "Xcode"] : []),
	...(isWindows
		? [
				`-DVCPKG_FEATURE_FLAGS=${cpuFeature === "AVX2" ? "simd" : ""}`,
				`--preset=Windows-${isDev ? "Debug" : "Release"}`,
				`-DWK_PREFERRED_CPU_FEATURES=${cpuFeature}`,
			]
		: []),
];

function exec(file: string, commandArgs: string[]) {
	execFileSync(file, commandArgs, { stdio: [0, 1, 2], cwd: __dirname });
}

function build() {
	const cmakePath = getCmakePath();

	// Configure project
	log(`Running cmake with flags: ${CmakeFlagsList.join(" ")}`);
	exec(cmakePath, ["-S", __dirname, "-B", buildDirectory, ...CmakeFlagsList]);

	if (isDev) {
		// Create directory with build artifacts ahead of time
		mkdirSync(binaryDirectory, { recursive: true });

		// Dev extension must point at the Debug artifacts, never a stale Release copy.
		rmSync(outputDirectory, { recursive: true, force: true });
		makeLink(binaryDirectory, outputDirectory);
		if (resolve(readlinkSync(outputDirectory)) !== resolve(binaryDirectory)) {
			throw new Error(
				`Debug plugin link points to "${readlinkSync(outputDirectory)}", expected "${binaryDirectory}"`,
			);
		}

		// Create link to resources folder
		makeLink(
			join(__dirname, assetsFolder),
			join(buildDirectory, binaryDirName, assetsFolder),
		);

		progress("Now you can compile Binaries from IDE");
		return;
	}

	// Execute build
	const buildArgs = isWindows
		? ["--build", "--preset", `Windows-${isDev ? "Debug" : "Release"}-Build`]
		: ["--build", buildDirectory, "--config", activeConfiguration];
	exec(cmakePath, [...buildArgs, "--target", "ScAnimatePlugin", "--parallel"]);

	// Copy builded artifacts
	copyDir(binaryDirectory, outputDirectory);
	progress("Done");
}

const config =
	"#pragma once\n" +
	"\n" +
	"namespace sc::Adobe\n" +
	"{\n" +
	`constexpr const char*  PUBLISHER_NAME =						"${publisherName}";\n` +
	`constexpr const char*  PUBLISHER_UNIVERSAL_NAME =			    "${publisherId}";\n` +
	"\n" +
	`constexpr const char*  PUBLISH_SETTINGS_UI_ID =				"${publisherUi}";\n` +
	"\n" +
	`constexpr const char*  DOCTYPE_NAME =						    "${doctypeName}";\n` +
	`constexpr const char*  DOCTYPE_UNIVERSAL_NAME =				"${doctypeId}";\n` +
	"\n" +
	`constexpr int  PLUGIN_VERSION_MAJOR =				            ${MAJOR};\n` +
	`constexpr int  PLUGIN_VERSION_MINOR =				            ${MINOR};\n` +
	`constexpr int  PLUGIN_VERSION_MAINTENANCE =			        ${MAINTENANCE};\n` +
	`#define  __SC_ANIMATE_VERSION__			                    "${MAJOR}.${MINOR}.${MAINTENANCE}"\n` +
	"}";

writeFileSync(
	join(__dirname, "supercell-flash-plugin/source/PluginConfiguration.h"),
	config,
	"utf-8",
);

// Always refresh resources: the old `existsSync` guard kept deleted assets alive.
const dstResourceFolder = join(libPath, assetsFolder);
if (existsSync(dstResourceFolder)) {
	removeFiles([dstResourceFolder]);
}
if (isDev) {
	makeLink(join(__dirname, assetsFolder), dstResourceFolder);
} else {
	copyDir(join(__dirname, assetsFolder), dstResourceFolder);
}

build();
writeFileSync(join(outputPath, "fcm.xml"), "");

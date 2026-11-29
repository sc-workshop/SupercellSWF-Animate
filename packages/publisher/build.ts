import { existsSync, readdirSync, rmSync } from "node:fs";
import { join } from "path";
import { copyDir, makeLink, progress } from "../../scripts/utils";

const args = process.argv;
const isDebug = args[2] === "development";
const buildFolder = join(__dirname, isDebug ? "build_debug" : "build");
const outputPath = args[3];

progress(`Copying files to ${outputPath}`);
if (isDebug) {
	if (!existsSync(outputPath)) {
		makeLink(buildFolder, outputPath);
	}
} else {
	if (existsSync(buildFolder)) {
		for (const file of readdirSync(buildFolder)) {
			if (file.endsWith(".map")) rmSync(join(buildFolder, file));
		}
	}
	copyDir(buildFolder, outputPath);
}

progress("Done");

#!/usr/bin/env python3
"""Automatyczne pomiary czasu programu obliczającego przybliżenie PI."""

import csv
import math
import re
import subprocess
import sys
from pathlib import Path


SUBDIVISIONS_TO_TEST = (100_000_000, 1_000_000_000, 3_000_000_000)
THREAD_COUNTS = range(1, 51)
TIMEOUT_SECONDS = 600

# Wyrażenia odpowiadają etykietom wypisywanym przez aktualny program C++.
PI_PATTERN = re.compile(
    r"Przyblizona wartosc PI:\s*"
    r"([+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)",
    re.MULTILINE,
)
TIME_PATTERN = re.compile(
    r"^Czas obliczen:\s*(\S+)\s*s\b",
    re.MULTILINE,
)

CSV_COLUMNS = (
    "subdivisions",
    "threads",
    "pi_approximation",
    "elapsed_seconds",
    "status",
    "error",
)


def executable_path(script_directory):
    """Zwraca ścieżkę programu właściwą dla bieżącego systemu."""
    executable_name = "main.exe" if sys.platform == "win32" else "main"
    return script_directory / executable_name


def output_value(pattern, output):
    """Pobiera pierwszą wartość pasującą do wyrażenia regularnego."""
    match = pattern.search(output)
    return match.group(1) if match else ""


def run_test(executable, subdivisions, thread_count):
    """Uruchamia jeden pomiar i zwraca rekord gotowy do zapisania w CSV."""
    row = {
        "subdivisions": subdivisions,
        "threads": thread_count,
        "pi_approximation": "",
        "elapsed_seconds": "",
        "status": "ERROR",
        "error": "",
    }
    test_input = f"{subdivisions}\n{thread_count}\n"

    try:
        completed = subprocess.run(
            [str(executable)],
            input=test_input,
            capture_output=True,
            text=True,
            timeout=TIMEOUT_SECONDS,
            check=False,
        )
    except FileNotFoundError:
        row["error"] = f"Nie znaleziono pliku wykonywalnego: {executable}"
        return row
    except subprocess.TimeoutExpired:
        row["status"] = "TIMEOUT"
        row["error"] = f"Przekroczono limit czasu ({TIMEOUT_SECONDS} s)."
        return row
    except OSError as error:
        row["error"] = f"Nie można uruchomić programu: {error}"
        return row

    stdout = completed.stdout or ""
    stderr = completed.stderr or ""
    row["pi_approximation"] = output_value(PI_PATTERN, stdout)
    row["elapsed_seconds"] = output_value(TIME_PATTERN, stdout)

    if not row["pi_approximation"]:
        print(
            "Nie znaleziono przybliżenia PI w wyjściu programu.",
            file=sys.stderr,
        )
        print(f"stdout:\n{stdout or '<puste>'}", file=sys.stderr)
        print(f"stderr:\n{stderr or '<puste>'}", file=sys.stderr)

    elapsed_error = ""
    if row["elapsed_seconds"]:
        try:
            elapsed_time = float(row["elapsed_seconds"])
        except ValueError:
            elapsed_error = "Czas obliczeń nie jest poprawną liczbą."
        else:
            if not math.isfinite(elapsed_time):
                elapsed_error = "Czas obliczeń nie jest wartością skończoną."
            elif elapsed_time < 0:
                elapsed_error = "Czas obliczeń jest ujemny."

    if completed.returncode != 0:
        details = stderr.strip() or stdout.strip()
        row["error"] = f"Program zakończył się kodem {completed.returncode}."
        if details:
            row["error"] += f" Szczegóły: {details}"
        if elapsed_error:
            row["error"] += f" {elapsed_error}"
    elif not row["elapsed_seconds"]:
        row["error"] = "Nie znaleziono czasu obliczeń w wyjściu programu."
    elif elapsed_error:
        row["error"] = elapsed_error
    elif not row["pi_approximation"]:
        row["error"] = "Nie znaleziono przybliżenia PI w wyjściu programu."
    else:
        row["status"] = "OK"

    return row


def generate_plot(plot_path, rows):
    """Tworzy wykres czasów dla udanych pomiarów."""
    try:
        import matplotlib.pyplot as plt
    except ModuleNotFoundError as error:
        if error.name == "matplotlib":
            print(
                "Nie znaleziono biblioteki matplotlib. Zainstaluj ją poleceniem: "
                "python -m pip install matplotlib",
                file=sys.stderr,
            )
            return False
        raise

    figure, axes = plt.subplots()
    for subdivisions in SUBDIVISIONS_TO_TEST:
        successful_rows = [
            row
            for row in rows
            if row["subdivisions"] == subdivisions and row["status"] == "OK"
        ]
        successful_rows.sort(key=lambda row: row["threads"])

        axes.plot(
            [row["threads"] for row in successful_rows],
            [float(row["elapsed_seconds"]) for row in successful_rows],
            marker="o",
            label=f"{subdivisions:,} podziałów".replace(",", " "),
        )

    axes.set_title("Czas obliczania przybliżenia PI")
    axes.set_xlabel("Liczba wątków")
    axes.set_ylabel("Czas obliczeń [s]")
    axes.grid(True)
    axes.legend()
    figure.tight_layout()
    figure.savefig(plot_path)
    plt.close(figure)
    return True


def main():
    script_directory = Path(__file__).resolve().parent
    executable = executable_path(script_directory)
    if not executable.exists() or not executable.is_file():
        print(
            f"Brak pliku wykonywalnego lub wskazana ścieżka nie jest plikiem: "
            f"{executable}",
            file=sys.stderr,
        )
        sys.exit(1)

    results_path = script_directory / "results.csv"
    plot_path = script_directory / "benchmark.png"
    total_tests = len(SUBDIVISIONS_TO_TEST) * len(THREAD_COUNTS)
    completed_tests = 0
    rows = []

    print(f"Program: {executable}")
    print(f"Wyniki CSV: {results_path}")

    with results_path.open("w", newline="", encoding="utf-8") as csv_file:
        writer = csv.DictWriter(csv_file, fieldnames=CSV_COLUMNS)
        writer.writeheader()
        csv_file.flush()

        for subdivisions in SUBDIVISIONS_TO_TEST:
            for thread_count in THREAD_COUNTS:
                completed_tests += 1
                print(
                    f"[{completed_tests}/{total_tests}] "
                    f"Podziały: {subdivisions}, wątki: {thread_count}...",
                    flush=True,
                )

                row = run_test(executable, subdivisions, thread_count)
                rows.append(row)
                writer.writerow(row)
                csv_file.flush()
                print(f"  Status: {row['status']}" + (
                    f" — {row['error']}" if row["error"] else ""
                ))

    if generate_plot(plot_path, rows):
        print(f"Wykres zapisano do: {plot_path}")


if __name__ == "__main__":
    main()

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <new>
#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

bool parsePositiveUint64(const std::string& text, std::uint64_t& value)
{
	if (text.empty())
	{
		return false;
	}

	const char* begin = text.data();
	const char* end = begin + text.size();
	const auto result = std::from_chars(begin, end, value);

	// Odrzucamy bledy konwersji, dodatkowe znaki i wartosc zero.
	return result.ec == std::errc{} && result.ptr == end && value > 0;
}

struct WorkerData
{
	std::uint64_t begin;
	std::uint64_t end;
	double width;
	double* result;
	std::atomic<std::size_t>* completedCount;
};

void* workerEntry(void* argument) noexcept
{
	const auto* data = static_cast<const WorkerData*>(argument);

	// Lambda oblicza sumy prostokatow tylko dla zakresu tego watku.
	const auto integrateRange = [data]() noexcept
	{
		const auto integrand = [](double x) noexcept
		{
			return 1.0 / (1.0 + x * x);
		};

		double sum = 0.0;
		for (std::uint64_t i = data->begin; i < data->end; ++i)
		{
			const double midpoint =
				(static_cast<double>(i) + 0.5) * data->width;
			sum += integrand(midpoint);
		}
		return sum;
	};

	// Kazdy watek zapisuje wyłącznie do swojego elementu wynikowego.
	*data->result = integrateRange();
	data->completedCount->fetch_add(1, std::memory_order_acq_rel);
	return nullptr;
}

void waitForWorkers(
	const std::atomic<std::size_t>& completedCount,
	std::size_t expectedCount) noexcept
{
	while (completedCount.load(std::memory_order_acquire) < expectedCount)
	{
		sched_yield();
	}
}

bool calculatePi(
	std::uint64_t subdivisions,
	std::uint64_t threadCount,
	double& piApproximation,
	std::string& errorMessage)
{
	const std::uint64_t effectiveThreadCount =
		subdivisions < threadCount ? subdivisions : threadCount;
	if (effectiveThreadCount >
		static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
	{
		errorMessage = "Liczba watkow jest zbyt duza dla tego systemu.";
		return false;
	}

	const std::size_t workerCount = static_cast<std::size_t>(effectiveThreadCount);
	std::atomic<std::size_t> completedCount{ 0 };
	std::vector<pthread_t> threads;
	std::vector<WorkerData> workerData;
	std::vector<double> partialSums;

	try
	{
		threads.resize(workerCount);
		workerData.resize(workerCount);
		partialSums.resize(workerCount, 0.0);
	}
	catch (const std::bad_alloc&)
	{
		errorMessage = "Brak pamieci na dane watkow.";
		return false;
	}
	catch (const std::length_error&)
	{
		errorMessage = "Liczba watkow przekracza mozliwy rozmiar tablic.";
		return false;
	}

	const double width = 1.0 / static_cast<double>(subdivisions);
	const std::uint64_t baseRange = subdivisions / effectiveThreadCount;
	const std::uint64_t remainder = subdivisions % effectiveThreadCount;
	std::uint64_t nextBegin = 0;

	for (std::size_t i = 0; i < workerCount; ++i)
	{
		const std::uint64_t extra =
			i < static_cast<std::size_t>(remainder) ? 1 : 0;
		const std::uint64_t rangeSize = baseRange + extra;

		workerData[i] = {
			nextBegin, nextBegin + rangeSize, width, &partialSums[i], &completedCount
		};
		nextBegin += rangeSize;
	}

	std::size_t createdCount = 0;
	for (; createdCount < workerCount; ++createdCount)
	{
		const int result = pthread_create(
			&threads[createdCount], nullptr, workerEntry, &workerData[createdCount]);
		if (result != 0)
		{
			errorMessage = "pthread_create nie powiodlo sie: " +
				std::error_code(result, std::generic_category()).message();

			// W razie bledu tworzenia czekamy na wszystkie watki juz uruchomione.
			bool joinFailed = false;
			for (std::size_t i = 0; i < createdCount; ++i)
			{
				const int joinResult = pthread_join(threads[i], nullptr);
				if (joinResult != 0)
				{
					joinFailed = true;
					errorMessage += "; pthread_join nie powiodlo sie: " +
						std::error_code(joinResult, std::generic_category()).message();
				}
			}
			if (joinFailed)
			{
				waitForWorkers(completedCount, createdCount);
			}
			return false;
		}
	}

	bool joinFailed = false;
	for (std::size_t i = 0; i < workerCount; ++i)
	{
		const int result = pthread_join(threads[i], nullptr);
		if (result != 0)
		{
			if (!joinFailed)
			{
				errorMessage = "pthread_join nie powiodlo sie: " +
					std::error_code(result, std::generic_category()).message();
			}
			joinFailed = true;
		}
	}

	if (joinFailed)
	{
		waitForWorkers(completedCount, workerCount);
		return false;
	}

	// Redukcja jest wykonywana dopiero po zakonczeniu wszystkich watkow.
	double sum = 0.0;
	for (const double partialSum : partialSums)
	{
		sum += partialSum;
	}

	piApproximation = 4.0 * width * sum;
	return true;
}

int main()
{
	std::cout << "Podaj liczbe podzialow przedzialu: ";

	std::string input;
	if (!(std::cin >> input))
	{
		std::cerr << "Blad: nie udalo sie odczytac danych.\n";
		return 1;
	}

	std::uint64_t subdivisions = 0;
	if (!parsePositiveUint64(input, subdivisions))
	{
		std::cerr << "Blad: podaj dodatnia liczbe calkowita z zakresu uint64_t.\n";
		return 1;
	}

	std::cout << "Podaj liczbe watkow: ";
	if (!(std::cin >> input))
	{
		std::cerr << "Blad: nie udalo sie odczytac danych.\n";
		return 1;
	}

	std::uint64_t threadCount = 0;
	if (!parsePositiveUint64(input, threadCount))
	{
		std::cerr << "Blad: podaj dodatnia liczbe watkow.\n";
		return 1;
	}

	const auto start = std::chrono::steady_clock::now();
	double piApproximation = 0.0;
	std::string errorMessage;
	const bool success = calculatePi(subdivisions, threadCount, piApproximation, errorMessage);
	const auto finish = std::chrono::steady_clock::now();

	if (!success)
	{
		std::cerr << "Blad obliczen: " << errorMessage << '\n';
		return 1;
	}

	const std::chrono::duration<double> elapsed = finish - start;

	std::cout.precision(17);
	std::cout << "Przyblizona wartosc PI: " << piApproximation << '\n';
	std::cout << "Czas obliczen: " << elapsed.count() << " s\n";

	return 0;
}

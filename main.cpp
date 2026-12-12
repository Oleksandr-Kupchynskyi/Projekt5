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

/**
 * @brief Parsuje dodatnią liczbę całkowitą bez znaku z tekstu.
 *
 * Cały tekst musi zawierać poprawną liczbę z zakresu uint64_t większą od zera.
 *
 * @param text Tekst do sparsowania.
 * @param value Miejsce na sparsowaną wartość; jest ustawiane przy powodzeniu.
 * @return true, jeśli tekst zawiera poprawną dodatnią liczbę; w przeciwnym razie false.
 */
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

/**
 * @brief Dane i zakres obliczeń przekazywane pojedynczemu wątkowi pthread.
 *
 * Każdy wątek otrzymuje własny zakres i zapisuje wynik do osobnej sumy częściowej,
 * dzięki czemu wątki nie zapisują równocześnie do tego samego wyniku.
 */
struct WorkerData
{
	/** @brief Indeks pierwszego podziału należącego do wątku (włącznie). */
	std::uint64_t begin;
	/** @brief Indeks końcowy zakresu wątku (wyłącznie). */
	std::uint64_t end;
	/** @brief Szerokość pojedynczego podziału przedziału całkowania. */
	double width;
	/** @brief Wskaźnik na sumę częściową przeznaczoną wyłącznie dla tego wątku. */
	double* result;
	/** @brief Wspólny atomowy licznik ukończonych obliczeń wątków. */
	std::atomic<std::size_t>* completedCount;
};

/**
 * @brief Funkcja startowa wątku pthread obliczającego sumę częściową.
 *
 * Dla każdego podziału z przypisanego zakresu oblicza wartość funkcji
 * w środku podprzedziału i sumuje wysokości prostokątów. Wynik zapisuje
 * do pola result, a następnie atomowo zgłasza zakończenie obliczeń.
 *
 * @param argument Wskaźnik do danych zakresu typu WorkerData.
 * @return nullptr po zakończeniu obliczeń.
 */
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

/**
 * @brief Czeka, aż wskazana liczba wątków zgłosi zakończenie obliczeń.
 *
 * Atomowy odczyt licznika zapobiega wyścigowi danych; sched_yield pozwala
 * innym wątkom wykonywać pracę podczas oczekiwania.
 *
 * @param completedCount Atomowy licznik ukończonych obliczeń.
 * @param expectedCount Oczekiwana liczba ukończonych wątków.
 */
void waitForWorkers(
	const std::atomic<std::size_t>& completedCount,
	std::size_t expectedCount) noexcept
{
	while (completedCount.load(std::memory_order_acquire) < expectedCount)
	{
		sched_yield();
	}
}

/**
 * @brief Przybliża liczbę PI metodą prostokątów z punktami środkowymi.
 *
 * Dzieli przedział całkowania na subdivisions podprzedziałów i uruchamia
 * min(subdivisions, threadCount) wątków pthread. Każdy wątek otrzymuje
 * ciągły zakres: dzielona całkowicie liczba podziałów trafia do wszystkich
 * wątków, a reszta jest rozdzielana po jednym podziale pierwszym wątkom.
 * Wątki obliczają osobne sumy częściowe, które są łączone po ich zakończeniu.
 * Dla każdego podprzedziału używana jest wartość funkcji w jego punkcie
 * środkowym; suma jest mnożona przez szerokość podziału i przez 4, aby
 * przybliżyć PI z całki funkcji 1 / (1 + x^2) na przedziale [0, 1].
 *
 * @param subdivisions Liczba podziałów przedziału całkowania.
 * @param threadCount Żądana liczba wątków pthread.
 * @param piApproximation Miejsce na obliczone przybliżenie PI.
 * @param errorMessage Miejsce na opis błędu, jeśli obliczenia się nie powiodą.
 * @return true po poprawnym obliczeniu przybliżenia; false w przypadku błędu.
 */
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
			const int createError = result;
			int joinError = 0;
			int detachError = 0;
			bool joinFailed = false;
			for (std::size_t i = 0; i < createdCount; ++i)
			{
				const int joinResult = pthread_join(threads[i], nullptr);
				if (joinResult != 0)
				{
					joinFailed = true;
					if (joinError == 0)
					{
						joinError = joinResult;
					}

					const int detachResult = pthread_detach(threads[i]);
					if (detachResult != 0 && detachError == 0)
					{
						detachError = detachResult;
					}
				}
			}
			if (joinFailed)
			{
				waitForWorkers(completedCount, createdCount);
			}

			errorMessage = "pthread_create nie powiodlo sie: " +
				std::error_code(createError, std::generic_category()).message();
			if (joinError != 0)
			{
				errorMessage += "; pthread_join nie powiodlo sie: " +
					std::error_code(joinError, std::generic_category()).message();
			}
			if (detachError != 0)
			{
				errorMessage += "; pthread_detach nie powiodlo sie: " +
					std::error_code(detachError, std::generic_category()).message();
			}
			return false;
		}
	}

	bool joinFailed = false;
	int joinError = 0;
	int detachError = 0;
	for (std::size_t i = 0; i < workerCount; ++i)
	{
		const int result = pthread_join(threads[i], nullptr);
		if (result != 0)
		{
			if (joinError == 0)
			{
				joinError = result;
			}
			joinFailed = true;

			const int detachResult = pthread_detach(threads[i]);
			if (detachResult != 0 && detachError == 0)
			{
				detachError = detachResult;
			}
		}
	}

	if (joinFailed)
	{
		waitForWorkers(completedCount, workerCount);
		errorMessage = "pthread_join nie powiodlo sie: " +
			std::error_code(joinError, std::generic_category()).message();
		if (detachError != 0)
		{
			errorMessage += "; pthread_detach nie powiodlo sie: " +
				std::error_code(detachError, std::generic_category()).message();
		}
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

/**
 * @brief Uruchamia program, pobiera dane wejściowe i wyświetla wynik.
 *
 * Odczytuje liczbę podziałów i wątków, wywołuje calculatePi oraz mierzy czas
 * obliczeń za pomocą std::chrono::steady_clock.
 *
 * @return 0 po poprawnym zakończeniu; 1, jeśli odczyt danych lub obliczenia
 * zakończą się błędem.
 */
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

<?php
declare(strict_types=1);

namespace Acme\Route;

use Monolog\Logger;

final class Greeter
{
    public function greet(string $who): string
    {
        $log = new Logger('x');
        return 'hello ' . $who . (string) $log->getName();
    }
}
